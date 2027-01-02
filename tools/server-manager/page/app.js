// The control page. It asks the machine every two seconds and shows what it hears.
// All text from players and servers goes in as text, never as HTML.
import { showSettings } from "./settings.js";
import { element, post, get, NotSignedInError } from "./tools.js";

const REFRESH_MS = 2000;
const byId = (id) => document.getElementById(id);

let machine = null; // what /api/start tells
let servers = [];
let chosenId = "";
let view = "overview"; // overview, settings or log
let shownKey = ""; // which server and view are built at the moment
let shownLogCount = 0;
let refreshTimer = 0;
// Counts up, so that an answer which arrives late never replaces a newer one.
let refreshNumber = 0;
const seenRefusals = new Map();
let busyIds = new Set();

function showMessage(text, isError = false) {
    const message = byId("message");
    message.textContent = text;
    message.className = isError ? "error" : "good";
}

function askFirst(title, text, yes) {
    const dialog = byId("confirm");
    byId("confirm-title").textContent = title;
    byId("confirm-text").textContent = text;
    byId("confirm-yes").textContent = yes;
    dialog.returnValue = "no";
    dialog.showModal();
    return new Promise((resolve) => {
        dialog.onclose = () => resolve(dialog.returnValue === "yes");
    });
}

// --- Sign-in

async function openPage() {
    clearTimeout(refreshTimer);
    let start;
    try {
        start = await get("/api/start");
    } catch {
        byId("offline").hidden = false;
        refreshTimer = setTimeout(openPage, REFRESH_MS);
        return;
    }
    byId("offline").hidden = true;
    machine = start;
    document.title = `${start.title} – Core Critical servers`;
    const isSignedIn = start.is_signed_in;
    byId("sign-in").hidden = isSignedIn;
    byId("control").hidden = !isSignedIn;
    byId("sign-out").hidden = !isSignedIn;
    byId("machines").hidden = !isSignedIn;
    byId("machine-address").textContent = isSignedIn ? start.address : "";
    if (!isSignedIn) {
        byId("summary").textContent = "";
        showMessage("");
        byId("sign-in-text").textContent = start.has_password
            ? `The game servers on ${start.title}.`
            : `${start.title} has no password yet. Set one on the machine itself; README.md says how.`;
        byId("password").focus();
        return;
    }
    const here = element("a", { href: "/", "aria-current": "page" }, start.title);
    const others = start.links.map((link) => element("a", { href: link.url }, link.name));
    byId("machines").replaceChildren(here, ...others);
    await refresh();
}

byId("sign-in").addEventListener("submit", async (event) => {
    event.preventDefault();
    const password = byId("password");
    const error = byId("sign-in-error");
    error.textContent = "";
    try {
        await post("/api/sign-in", { password: password.value });
        password.value = "";
        await openPage();
    } catch (problem) {
        error.textContent = problem.message;
        password.select();
    }
});

byId("sign-out").addEventListener("click", async () => {
    try {
        await post("/api/sign-out", {});
    } catch (problem) {
        if (!(problem instanceof NotSignedInError)) {
            showMessage(problem.message, true);
            return;
        }
    }
    shownKey = "";
    byId("server").replaceChildren();
    await openPage();
});

// --- Asking and acting

async function refresh() {
    clearTimeout(refreshTimer);
    refreshNumber += 1;
    const number = refreshNumber;
    try {
        const answer = await get("/api/servers");
        if (number !== refreshNumber) return;
        servers = answer.servers;
        byId("offline").hidden = true;
        reportRefusals();
        draw();
        if (view === "log") await refreshLog();
    } catch (problem) {
        if (number !== refreshNumber) return;
        if (problem instanceof NotSignedInError) {
            shownKey = "";
            await openPage();
            return;
        }
        byId("offline").hidden = false;
    }
    if (number === refreshNumber) refreshTimer = setTimeout(refresh, REFRESH_MS);
}

// The game server answers a command in its own time, so its "no" comes with a later refresh.
function reportRefusals() {
    for (const server of servers) {
        const seen = seenRefusals.get(server.id);
        if (seen !== undefined && server.refusal_count > seen) {
            showMessage(`${server.name}: ${server.refusal}`, true);
        }
        seenRefusals.set(server.id, server.refusal_count);
    }
}

async function act(server, action, value, doneText) {
    busyIds.add(server.id);
    draw();
    showMessage("Working…");
    try {
        await post(`/api/servers/${server.id}/action`, { action, value });
        showMessage(doneText);
    } catch (problem) {
        showMessage(problem.message, true);
    }
    busyIds.delete(server.id);
    await refresh();
}

byId("add-server").addEventListener("click", async () => {
    byId("add-server").disabled = true;
    try {
        const { id } = await post("/api/servers", {});
        chosenId = id;
        view = "settings";
        showMessage("Added. Check its settings, then start it.");
    } catch (problem) {
        showMessage(problem.message, true);
    }
    byId("add-server").disabled = false;
    await refresh();
});

// --- What is shown

function mapName(id) {
    const map = machine.maps.find((candidate) => candidate.id === id);
    return map ? map.name : id || "–";
}

function clock(seconds) {
    return `${Math.floor(seconds / 60)}:${String(seconds % 60).padStart(2, "0")}`;
}

function describeState(server) {
    if (server.state === "stopped") return ["Stopped", "muted"];
    if (server.state === "starting") return ["Starting…", "amber"];
    if (server.state === "failed") return ["Has a problem", "error"];
    if (server.phase === "loading") return [`Loading ${mapName(server.map)}`, "amber"];
    if (server.phase === "round") return [`Playing ${mapName(server.map)}`, "good"];
    return [server.player_count > 0 ? "In the lobby" : "Waiting for players", "good"];
}

function draw() {
    if (!servers.some((server) => server.id === chosenId)) {
        chosenId = servers.length > 0 ? servers[0].id : "";
        view = "overview";
    }
    drawList();
    const server = servers.find((candidate) => candidate.id === chosenId);
    const key = `${chosenId} ${view}`;
    if (key !== shownKey) {
        shownKey = key;
        buildServer(server);
    }
    if (server) fillServer(server);
    const running = servers.filter((candidate) => candidate.state === "running");
    const players = running.reduce((sum, candidate) => sum + candidate.player_count, 0);
    byId("summary").textContent =
        `${running.length} of ${servers.length} servers running, ${players} players`;
}

// Keeps the entries that are there, so that the keyboard's place in the list is not lost.
function drawList() {
    const list = byId("servers");
    const ids = servers.map((server) => server.id).join(" ");
    if (list.dataset.ids !== ids) {
        list.dataset.ids = ids;
        const entries = servers.map((server) => {
            const entry = element("button", { class: "server-entry" });
            entry.append(element("strong"), element("span"), element("span", { class: "muted" }));
            entry.addEventListener("click", () => {
                chosenId = server.id;
                if (view === "settings") view = "overview";
                draw();
                if (view === "log") refresh();
            });
            return entry;
        });
        const nothing = element("p", { class: "muted" }, "There is none yet.");
        list.replaceChildren(...(entries.length > 0 ? entries : [nothing]));
    }
    servers.forEach((server, index) => {
        const entry = list.children[index];
        const [text, colour] = describeState(server);
        entry.setAttribute("aria-current", String(server.id === chosenId));
        entry.children[0].textContent = server.name;
        entry.children[1].textContent = text;
        entry.children[1].className = colour;
        entry.children[2].textContent = `${server.player_count}/${server.max_players} players, port ${server.port}`;
    });
}

function buildServer(server) {
    const card = byId("server");
    card.hidden = !server;
    card.replaceChildren();
    if (!server) return;
    const hero = element("div", { class: "hero" });
    hero.append(element("h2", { id: "state" }), element("h1", { id: "name" }));
    hero.append(element("p", { id: "address", class: "muted" }));
    hero.append(element("div", { id: "power", class: "buttons" }));
    const tabs = element("div", { class: "tabs" });
    for (const [id, text] of [
        ["overview", "Overview"],
        ["settings", "Settings"],
        ["log", "Log"],
    ]) {
        const tab = element("button", { "aria-pressed": String(id === view) }, text);
        tab.addEventListener("click", () => {
            view = id;
            draw();
            if (view === "log") refresh();
        });
        tabs.append(tab);
    }
    const panel = element("div", { id: "panel", class: "panel" });
    card.append(hero, tabs, panel);
    if (view === "settings") showSettings(panel, server, machine, showMessage, refresh);
    if (view === "log") {
        shownLogCount = 0;
        panel.append(element("pre", { id: "log", class: "log", tabindex: "0" }));
    }
    if (view === "overview") buildOverview(panel, server);
}

function buildOverview(panel, server) {
    panel.append(
        element("div", { id: "problem", class: "box alert", hidden: "" }),
        element("div", { id: "new-settings", class: "box", hidden: "" }, [
            "The settings have changed. They count from the next start of the server.",
        ]),
        element("dl", { id: "facts", class: "facts" }),
    );
    const round = element("div", { class: "box" }, [element("h3", {}, "ROUND")]);
    const row = element("div", { class: "row" });
    const startRound = element("button", { id: "start-round", class: "secondary" }, "Start now");
    startRound.addEventListener("click", () =>
        act(chosen(), "start_round", null, "The round is being started."),
    );
    const endRound = element("button", { id: "end-round", class: "secondary" }, "End the round");
    endRound.addEventListener("click", async () => {
        // Not chosen() after the question: in the meantime that can be another server.
        const shown = chosen();
        const text = "Everybody goes back to the lobby, and nobody has won.";
        if (await askFirst("End this round?", text, "End the round")) {
            act(shown, "end_round", null, "The round is over.");
        }
    });
    row.append(startRound, endRound);
    const mapLabel = element("label", { for: "next-map" }, "Next map");
    const mapSelect = element("select", { id: "next-map" });
    for (const map of machine.maps) {
        mapSelect.append(element("option", { value: map.id }, `${map.name} (${map.size})`));
    }
    mapSelect.addEventListener("change", () => {
        const text = `Next map: ${mapName(mapSelect.value)}.`;
        act(chosen(), "next_map", mapSelect.value, text);
    });
    const mapField = element("div", { class: "field" }, [mapLabel, mapSelect]);
    round.append(mapField, element("div", { class: "buttons" }, [row]));
    panel.append(round);
    const isPublic = element("input", { type: "checkbox", id: "is-public" });
    isPublic.addEventListener("change", () => {
        const text = isPublic.checked
            ? "Everybody can find this server now."
            : "The server is being taken off the list.";
        act(chosen(), "set_public", isPublic.checked, text);
    });
    panel.append(
        element("div", { class: "box" }, [
            element("h3", {}, "PUBLIC SERVER LIST"),
            element("label", { class: "check" }, [
                isPublic,
                "Show this server to everybody in the launcher",
            ]),
            element("p", { id: "public-state", class: "muted" }),
        ]),
    );
    panel.append(
        element("div", { class: "box" }, [
            element("h3", {}, "PLAYERS"),
            element("div", { id: "players" }),
        ]),
        element("div", { id: "result", class: "box", hidden: "" }),
    );
    if (server.state === "stopped") mapSelect.value = "";
}

function chosen() {
    return servers.find((server) => server.id === chosenId);
}

function fillServer(server) {
    const [stateText, colour] = describeState(server);
    byId("state").textContent = stateText.toUpperCase();
    byId("state").className = colour;
    byId("name").textContent = server.name;
    byId("address").textContent = `${machine.address}:${server.port}`;
    fillPower(server);
    if (view !== "overview") return;

    const problem = byId("problem");
    problem.hidden = !server.problem;
    problem.textContent = server.problem;
    byId("new-settings").hidden = !server.has_new_settings;

    const facts = [
        ["Players", `${server.player_count} of ${server.max_players}`],
        ["Map", server.map ? mapName(server.map) : "–"],
        ["Time left", server.time_left === null ? "–" : clock(server.time_left)],
        ["Next round", server.timer_left === null ? "–" : `in ${server.timer_left} s`],
    ];
    byId("facts").replaceChildren(
        ...facts.map(([name, value]) =>
            element("div", {}, [element("dt", {}, name), element("dd", {}, value)]),
        ),
    );

    const isRunning = server.state === "running" && !busyIds.has(server.id);
    byId("start-round").disabled =
        !isRunning || server.phase !== "lobby" || server.player_count < 2;
    byId("end-round").disabled = !isRunning || server.phase === "lobby";
    const mapSelect = byId("next-map");
    mapSelect.disabled = !isRunning;
    // Not while the operator has the list open.
    if (document.activeElement !== mapSelect) mapSelect.value = server.next_map;
    fillPublic(server);
    fillPlayers(server);
    fillResult(server.last_result);
}

function fillPublic(server) {
    const isPublic = byId("is-public");
    isPublic.disabled = busyIds.has(server.id);
    isPublic.checked = server.is_public;
    byId("public-state").textContent = describePublic(server);
}

function describePublic(server) {
    const name =
        "The list shows its name, map and number of players, and no address. " +
        "Whoever selects or joins the server can find out its address.";
    if (!server.is_public) return `Only people who know the address find it. ${name}`;
    if (server.state !== "running") return "It is in the list while it runs.";
    if (server.public_list.problem) return `Not up to date. ${server.public_list.problem}`;
    return server.public_list.is_listed ? `It is in the list. ${name}` : "It will be listed soon.";
}

function fillPower(server) {
    const power = byId("power");
    const isBusy = busyIds.has(server.id);
    const isStopped = server.state === "stopped";
    const key = `${isStopped} ${isBusy}`;
    if (power.dataset.key === key) return;
    power.dataset.key = key;
    const buttons = [];
    const add = (text, style, onClick) => {
        const button = element("button", { class: style }, text);
        button.disabled = isBusy;
        button.addEventListener("click", onClick);
        buttons.push(button);
    };
    if (isStopped) {
        add("▶  START", "primary", () => act(chosen(), "start", null, "The server is starting."));
        add("Remove…", "secondary", removeServer);
    } else {
        add("Restart", "primary small", () => stopOrRestart("restart"));
        add("Stop", "secondary", () => stopOrRestart("stop"));
    }
    power.replaceChildren(...buttons);
}

async function stopOrRestart(action) {
    const server = chosen();
    const isStop = action === "stop";
    const title = `${isStop ? "Stop" : "Restart"} ${server.name}?`;
    const text =
        server.player_count > 0
            ? `This ends the round and sends all ${server.player_count} players away.`
            : "Nobody is on it at the moment.";
    if (!(await askFirst(title, text, isStop ? "Stop" : "Restart"))) return;
    act(server, action, null, isStop ? "The server has stopped." : "The server is starting again.");
}

async function removeServer() {
    const server = chosen();
    const text = "It disappears from this page. Its settings file is kept on the machine.";
    if (!(await askFirst(`Remove ${server.name}?`, text, "Remove"))) return;
    act(server, "remove", null, `${server.name} is removed.`);
}

function fillPlayers(server) {
    const box = byId("players");
    const key = JSON.stringify([server.players, server.state]);
    if (box.dataset.key === key) return;
    box.dataset.key = key;
    if (server.players.length === 0) {
        box.replaceChildren(element("p", { class: "muted" }, "Nobody is here."));
        return;
    }
    const rows = server.players.map((player) => {
        const kick = element("button", { class: "secondary small" }, "Remove");
        kick.addEventListener("click", async () => {
            const text = "The player can join again by hand.";
            if (!(await askFirst(`Remove ${player.name}?`, text, "Remove"))) return;
            // A server that was started again gives the numbers to other players.
            const now = servers.find((other) => other.id === server.id);
            const isHere = now?.players.some(
                (other) => other.id === player.id && other.name === player.name,
            );
            if (isHere) act(now, "kick", player.id, `${player.name} is removed.`);
            else showMessage(`${player.name} has already left.`, true);
        });
        const name = element("span", {}, player.name);
        if (player.away) name.append(element("span", { class: "amber" }, " (connection lost)"));
        return element("div", { class: "row player" }, [name, kick]);
    });
    box.replaceChildren(...rows);
}

function fillResult(result) {
    const box = byId("result");
    box.hidden = !result;
    if (!result) return;
    const head = element(
        "tr",
        {},
        ["Pilot", "Kills", "Suicides"].map((text) => element("th", {}, text)),
    );
    const rows = result.scores.map((score) =>
        element(
            "tr",
            {},
            [score.name, score.kills, score.suicides].map((text) =>
                element("td", {}, String(text)),
            ),
        ),
    );
    const outcome = result.winner ? `${result.winner} won` : "A draw";
    box.replaceChildren(
        element("h3", {}, "LAST ROUND"),
        element("p", {}, `${outcome} on ${mapName(result.map)}.`),
        element("table", {}, [head, ...rows]),
    );
}

async function refreshLog() {
    const log = byId("log");
    const after = shownLogCount;
    const answer = await get(`/api/servers/${chosenId}/log?after=${after}`);
    // Another answer was faster, or another log is shown by now.
    if (!log || log !== byId("log") || after !== shownLogCount) return;
    // The machine's program was started again and counts from the beginning.
    if (answer.count < shownLogCount) {
        shownLogCount = 0;
        log.replaceChildren();
        return;
    }
    const isAtEnd = log.scrollTop + log.clientHeight >= log.scrollHeight - 20;
    for (const line of answer.lines) {
        const time = new Date(line.time * 1000).toLocaleTimeString();
        log.append(element("span", { class: "muted" }, time), `  ${line.text}\n`);
    }
    shownLogCount = answer.count;
    if (isAtEnd) log.scrollTop = log.scrollHeight;
}

openPage();
