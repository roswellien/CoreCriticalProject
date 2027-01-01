// The settings of one server. Which values are allowed, the server itself decides when they
// are saved; the limits here only help with typing.
import { element, get, post } from "./tools.js";

const LATE_JOIN = [
    ["immediate", "At once"],
    ["next-round", "In the next round"],
];
const ORDER = [
    ["sequential", "One after the other"],
    ["random", "Random"],
];
const KILL_LIMITS = [1, 5, 10, 20, 40, "unlimited"];
const TIME_LIMITS = [5, 10, 20, 30, "unlimited"];

const sameForBoth = (values) => values.map((value) => [value, String(value)]);

export async function showSettings(panel, server, machine, showMessage, refresh) {
    let settings;
    try {
        ({ settings } = await get(`/api/servers/${server.id}/settings`));
    } catch (problem) {
        panel.append(element("p", { class: "error" }, problem.message));
        return;
    }
    // What is stored, to notice if somebody else stores other settings in the meantime.
    let before = structuredClone(settings);
    const form = new SettingsForm(settings, machine);
    const error = element("p", { class: "error", role: "alert" });
    const save = element("button", { class: "primary" }, "SAVE");
    form.root.append(error, element("div", { class: "buttons" }, save));
    form.root.addEventListener("submit", async (event) => {
        event.preventDefault();
        error.textContent = "";
        save.disabled = true;
        try {
            const saved = structuredClone(form.settings);
            await post(`/api/servers/${server.id}/settings`, { settings: saved, before });
            before = saved;
            showMessage("Saved. The settings count from the next start of the server.");
            await refresh();
        } catch (problem) {
            error.textContent = `Not saved. ${problem.message}`;
        }
        save.disabled = false;
    });
    panel.replaceChildren(form.root);
}

// Every field writes into `settings`, which is sent as it is.
class SettingsForm {
    constructor(settings, machine) {
        this.settings = settings;
        this.root = element("form");
        const ports = sameForBoth(machine.ports);
        this.group("SERVER", [
            this.text("server", "name", "Name in the list", 63),
            this.number("server", "max_players", "Most players", 2, 8),
            this.choice("server", "port", "Port", ports),
        ]);
        this.group("RULES", [
            this.choice("rules", "kill_limit", "Kills to win", sameForBoth(KILL_LIMITS)),
            this.choice(
                "rules",
                "time_limit_minutes",
                "Minutes per round",
                sameForBoth(TIME_LIMITS),
            ),
            this.check("rules", "respawn", "Come back after being destroyed"),
        ]);
        this.group("START OF A ROUND", [
            this.check("start", "automatic", "Rounds start by themselves"),
            this.number("start", "min_players", "Players needed", 2, 8),
            this.number("start", "timer_seconds", "Countdown, in seconds", 5, 3600),
            this.number("start", "ready_seconds", "Countdown when all are ready", 1, 60),
            this.choice("start", "late_join", "Newcomers play", LATE_JOIN),
            this.number("start", "load_stall_seconds", "Seconds without loading progress", 10, 600),
            this.number("start", "load_limit_minutes", "Most minutes for loading", 1, 60),
        ]);
        this.maps(machine.maps);
        this.mechs(machine.mechs);
    }

    group(title, fields) {
        const box = element("div", { class: "box" }, [
            element("h3", {}, title),
            element("div", { class: "fields" }, fields),
        ]);
        this.root.append(box);
        return box;
    }

    field(key, label, input) {
        input.id = `setting-${key}`;
        return element("div", { class: "field" }, [
            element("label", { for: input.id }, label),
            input,
        ]);
    }

    text(section, key, label, longest) {
        const input = element("input", { type: "text", maxlength: longest, required: "" });
        input.value = this.settings[section][key];
        input.addEventListener("input", () => (this.settings[section][key] = input.value));
        return this.field(key, label, input);
    }

    number(section, key, label, least, most, step = 1) {
        const attributes = { type: "number", min: least, max: most, step, required: "" };
        const input = element("input", attributes);
        input.value = this.settings[section][key];
        input.addEventListener("input", () => (this.settings[section][key] = input.valueAsNumber));
        return this.field(key, `${label} (${least}–${most})`, input);
    }

    // The options keep their own type: a number in the list stays one in the settings.
    choice(section, key, label, options) {
        const select = element("select");
        for (const [, text] of options) select.append(element("option", {}, text));
        select.selectedIndex = options.findIndex(
            ([value]) => value === this.settings[section][key],
        );
        select.addEventListener("change", () => {
            this.settings[section][key] = options[select.selectedIndex][0];
        });
        return this.field(key, label, select);
    }

    check(section, key, label) {
        return this.checkbox(label, this.settings[section][key], (isOn) => {
            this.settings[section][key] = isOn;
        });
    }

    checkbox(label, isOn, onChange) {
        const input = element("input", { type: "checkbox" });
        input.checked = isOn;
        input.addEventListener("change", () => onChange(input.checked));
        return element("label", { class: "check" }, [input, label]);
    }

    maps(maps) {
        const own = this.settings.maps;
        const details = element("div");
        const draw = () => {
            details.replaceChildren();
            if (own.rotation === "all") return;
            const entries = own.rotation.map((id, index) =>
                this.rotationEntry(maps, id, index, draw),
            );
            const select = element("select", { "aria-label": "Map to add" });
            for (const map of maps) {
                select.append(element("option", { value: map.id }, `${map.name} (${map.size})`));
            }
            const add = element("button", { type: "button", class: "secondary" }, "Add");
            add.addEventListener("click", () => {
                own.rotation.push(select.value);
                draw();
            });
            details.append(element("ul", { class: "rotation" }, entries));
            details.append(element("div", { class: "fields" }, [select, element("div", {}, add)]));
        };
        const box = this.group("MAPS", [
            this.choice("maps", "order", "Order", ORDER),
            this.check(
                "maps",
                "fit_players",
                "Skip maps that are too big or small for the players",
            ),
            this.checkbox("All maps", own.rotation === "all", (isAll) => {
                own.rotation = isAll ? "all" : maps.map((map) => map.id);
                draw();
            }),
        ]);
        box.append(details);
        draw();
    }

    rotationEntry(maps, id, index, draw) {
        const { rotation } = this.settings.maps;
        const map = maps.find((candidate) => candidate.id === id);
        const entry = element("li", {}, element("span", {}, `${index + 1}. ${map.name}`));
        const button = (text, label, isPossible, change) => {
            const attributes = { type: "button", class: "secondary small" };
            const made = element(
                "button",
                { ...attributes, "aria-label": `${label} ${map.name}` },
                text,
            );
            made.disabled = !isPossible;
            made.addEventListener("click", () => {
                change();
                draw();
            });
            entry.append(made);
        };
        button("↑", "Earlier:", index > 0, () =>
            rotation.splice(index - 1, 0, ...rotation.splice(index, 1)),
        );
        button("✕", "Take out", rotation.length > 1, () => rotation.splice(index, 1));
        return entry;
    }

    mechs(mechs) {
        const own = this.settings.mechs;
        const details = element("div");
        const draw = () => {
            details.replaceChildren();
            if (own.stock_variants === "all") return;
            const boxes = mechs.flatMap((mech) =>
                mech.variants.map((variant) =>
                    this.checkbox(
                        `${variant} (${mech.tons} t)`,
                        own.stock_variants.includes(variant),
                        (isOn) => {
                            own.stock_variants = own.stock_variants.filter(
                                (other) => other !== variant,
                            );
                            if (isOn) own.stock_variants.push(variant);
                        },
                    ),
                ),
            );
            details.append(element("div", { class: "choices" }, boxes));
        };
        const box = this.group("MECHS", [
            this.number("mechs", "max_tons", "Heaviest mech, in tons", 30, 100, 5),
            this.check("mechs", "custom_variants", "Allow the players' own variants"),
            this.checkbox("All of the game's variants", own.stock_variants === "all", (isAll) => {
                const all = mechs.flatMap((mech) => mech.variants);
                own.stock_variants = isAll ? "all" : all;
                draw();
            }),
        ]);
        box.append(details);
        draw();
    }
}
