import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { DatabaseSync } from "node:sqlite";
import { beforeEach, test } from "node:test";
import { hostsHeardLately, saveHost } from "../functions/_lib/server-list/hosts.js";
import { estimatePing } from "../functions/_lib/server-list/ping.js";
import { mayVisit } from "../functions/_lib/server-list/visit-limit.js";
import { onRequestPost as askAddress } from "../functions/api/servers/[id]/address.js";
import { onRequestGet, onRequestPost } from "../functions/api/servers/index.js";

const SCHEMA = readFileSync(
    new URL("../migrations/server-list/0001_server_hosts.sql", import.meta.url),
    "utf8",
);
const HOST = "203.0.113.5";
const PLAYER = "198.51.100.7";
const SECRET = "ab".repeat(32);
const DENVER = { latitude: "39.74", longitude: "-104.99", clientTcpRtt: 12 };
const FRANKFURT = { latitude: "50.11", longitude: "8.68", clientTcpRtt: 9 };

let database;
let kept; // what Cloudflare's cache holds
let env;

// The part of D1's interface that the functions use, over a real SQLite database.
function d1Over(sqlite) {
    return {
        prepare(sql) {
            const statement = sqlite.prepare(sql);
            let values = [];
            return {
                bind(...given) {
                    values = given;
                    return this;
                },
                first: async () => statement.get(...values) ?? null,
                all: async () => ({ results: statement.all(...values) }),
                run: async () => statement.run(...values),
            };
        },
    };
}

beforeEach(() => {
    const sqlite = new DatabaseSync(":memory:");
    sqlite.exec(SCHEMA);
    database = d1Over(sqlite);
    env = { SERVER_LIST_DB: database };
    kept = new Map();
    globalThis.caches = {
        default: {
            match: async (key) => kept.get(key.url)?.clone(),
            put: async (key, response) => void kept.set(key.url, response),
        },
    };
});

function server(overrides = {}) {
    return {
        key: "main",
        name: "Core Critical 1",
        port: 27930,
        local_address: "10.0.0.3",
        protocol: 2,
        game_version: 40,
        players: 3,
        max_players: 8,
        map: "Beachhead",
        state: "playing",
        ...overrides,
    };
}

function report(body, { address = HOST, cf = DENVER, type = "application/json" } = {}) {
    const text = typeof body === "string" ? body : JSON.stringify(body);
    const headers = { "cf-connecting-ip": address, "content-type": type };
    const request = new Request("https://corecritical.dev/api/servers", {
        method: "POST",
        headers,
        body: text,
    });
    request.cf = cf;
    return onRequestPost({ request, env });
}

const message = (servers = [server()], secret = SECRET) => ({ format: 1, secret, servers });

async function list(cf = DENVER, isLater = true) {
    if (isLater) kept.delete("https://server-list.invalid/list");
    const request = new Request("https://corecritical.dev/api/servers");
    request.cf = cf;
    const response = await onRequestGet({ request, env });
    return { status: response.status, text: await response.text() };
}

const listed = async (cf) => JSON.parse((await list(cf)).text).servers;

function address(id, visitor = PLAYER) {
    const request = new Request(`https://corecritical.dev/api/servers/${id}/address`, {
        method: "POST",
        headers: { "cf-connecting-ip": visitor },
    });
    return askAddress({ request, env, params: { id } });
}

test("a reported server is listed without its address", async () => {
    assert.equal((await report(message())).status, 200);
    const { text } = await list();
    const [only] = JSON.parse(text).servers;
    assert.equal(only.name, "Core Critical 1");
    assert.equal(only.players, 3);
    assert.match(only.id, /^[0-9a-f]{32}$/);
    for (const hidden of [HOST, "10.0.0.3", "27930", SECRET, "39.74", "address", "port"])
        assert.ok(!text.includes(hidden), hidden);
});

test("a selected server tells where it is, and its own network the inner address", async () => {
    await report(message());
    const [{ id }] = await listed();
    assert.deepEqual(await (await address(id)).json(), { address: HOST, port: 27930 });
    const inside = await address(id, HOST);
    assert.deepEqual(await inside.json(), { address: "10.0.0.3", port: 27930 });
    assert.equal(inside.headers.get("cache-control"), "no-store");
    assert.equal((await address("0".repeat(32))).status, 404);
    assert.equal((await address("../../x")).status, 404);
});

test("one visitor cannot collect many addresses", async () => {
    await report(message());
    const [{ id }] = await listed();
    for (let visit = 0; visit < 30; visit++) assert.equal((await address(id)).status, 200);
    assert.equal((await address(id)).status, 429);
    assert.equal((await address(id, "198.51.100.8")).status, 200);
    // Any other address of the same IPv6 network is the same visitor.
    for (let visit = 0; visit < 30; visit++)
        assert.equal((await address(id, `2001:db8:1:2::${visit + 1}`)).status, 200);
    assert.equal((await address(id, "2001:db8:1:2:ffff::1")).status, 429);
    assert.equal((await address(id, "2001:db8:1:3::1")).status, 200);
});

test("many visitors at once cost one look into the database", async () => {
    await report(message());
    const first = await list();
    env = { SERVER_LIST_DB: { prepare: () => assert.fail("asked again") } };
    assert.deepEqual(await list(DENVER, false), first);
    const stored = await kept.get("https://server-list.invalid/list").text();
    for (const hidden of [HOST, "10.0.0.3", "27930"]) assert.ok(!stored.includes(hidden), hidden);
});

test("another website's page cannot let a browser report servers", async () => {
    for (const type of ["text/plain", "", "application/x-www-form-urlencoded"])
        assert.equal((await report(message(), { type })).status, 415);
    assert.equal(
        (await report(message(), { type: "application/json; charset=utf-8" })).status,
        200,
    );
});

test("new machines of one address are tried a limited number of times", async () => {
    const secretOf = (number) => String(number).padStart(64, "0");
    for (let i = 0; i < 20; i++) await report(message([], secretOf(i)));
    env = { SERVER_LIST_DB: { prepare: (sql) => countedOnly(sql) } };
    assert.equal((await report(message([], secretOf(21)))).status, 429);
});

// Lets a report look for its own row, and nothing more.
function countedOnly(sql) {
    assert.match(sql, /^SELECT .* WHERE host_key = \?$/);
    return database.prepare(sql);
}

test("several new machines at once all get their places, and no more than that", async () => {
    const now = Date.now();
    const secrets = Array.from({ length: 6 }, (_, i) => String(i).padStart(64, "0"));
    const at = { address: HOST, place: NOWHERE };
    const answers = await Promise.all(
        secrets.map((secret) => saveHost(database, message([], secret), at, now)),
    );
    assert.deepEqual(answers.sort(), ["full", "full", "saved", "saved", "saved", "saved"]);
});

test("a machine cannot move to an address that has enough of them", async () => {
    const now = Date.now();
    const at = (address) => ({ address, place: NOWHERE });
    const secretOf = (number) => String(number).padStart(64, "0");
    for (let i = 0; i < 4; i++) await saveHost(database, message([], secretOf(i)), at(HOST), now);
    await saveHost(database, message([], secretOf(4)), at("192.0.2.1"), now);
    const moved = () => saveHost(database, message([], secretOf(4)), at(HOST), now + 60_000);
    assert.equal(await moved(), "full");
    // One of the others makes room. Providers do give a home a new address at times.
    await saveHost(database, message([], secretOf(0)), at("192.0.2.2"), now + 60_000);
    assert.equal(await moved(), "saved");
});

test("one address lists sixteen servers, however many machines it has", async () => {
    const now = Date.now();
    const at = { address: HOST, place: NOWHERE };
    const servers = (count) =>
        Array.from({ length: count }, (_, i) => server({ key: `s${i}`, port: 27930 + i }));
    const other = "cd".repeat(32);
    assert.equal(await saveHost(database, message(servers(10)), at, now), "saved");
    assert.equal(await saveHost(database, message(servers(7), other), at, now), "full");
    assert.equal(await saveHost(database, message(servers(6), other), at, now), "saved");
    const more = message(servers(7), other);
    assert.equal(await saveHost(database, more, at, now + 60_000), "full");
    // The first machine has stopped reporting.
    assert.equal(await saveHost(database, more, at, now + 200_000), "saved");
});

test("reports of one address are limited, whatever becomes of them", async () => {
    for (let i = 0; i < 120; i++) await report(message());
    env = { SERVER_LIST_DB: { prepare: () => assert.fail("asked the database") } };
    assert.equal((await report(message())).status, 429);
});

test("a steady visitor gets a new counter every ten minutes", async () => {
    const limit = { name: "test", most: 10 };
    const start = 20_000 * 86_400_000;
    for (let minute = 0; minute < 60; minute++)
        assert.ok(await mayVisit(caches.default, limit, HOST, start + minute * 60_000), minute);
    for (let i = 0; i < 10; i++) await mayVisit(caches.default, limit, HOST, start);
    assert.equal(await mayVisit(caches.default, limit, HOST, start), false);
});

test("a machine that was off for more than a day is welcome again", async () => {
    const now = 20_000 * 86_400_000;
    const at = { address: HOST, place: NOWHERE };
    await saveHost(database, message(), at, now);
    assert.equal(await saveHost(database, message(), at, now + 90_000_000), "saved");
});

test("old machines are forgotten without new ones", async () => {
    const now = 20_000 * 86_400_000;
    const at = { address: HOST, place: NOWHERE };
    await saveHost(database, message(), at, now);
    await saveHost(database, message([], "cd".repeat(32)), at, now + 3_600_000);
    await saveHost(database, message([], "cd".repeat(32)), at, now + 90_000_000);
    const { results } = await database.prepare("SELECT host_key FROM server_hosts").all();
    assert.equal(results.length, 1);
});

test("the address comes from the connection, and must be IPv4", async () => {
    assert.equal((await report({ ...message(), address: "192.0.2.1" })).status, 400);
    for (const wrong of ["2001:db8::1", "", "1.2.3", "01.2.3.4"])
        assert.equal((await report(message(), { address: wrong })).status, 400, wrong);
    env.SERVER_LIST_BLOCKED_ADDRESSES = `192.0.2.9, ${HOST}`;
    assert.equal((await report(message())).status, 403);
});

test("a server keeps its id, and nobody else can change it", async () => {
    const now = Date.now();
    const at = { address: HOST, place: { delayMs: 5, latitude: 1, longitude: 1 } };
    assert.equal(await saveHost(database, message(), at, now), "saved");
    const before = (await hostsHeardLately(database, now))[0].servers[0].id;
    assert.equal(await saveHost(database, message(), at, now + 60_000), "saved");
    const other = message([server({ name: "Copy" })], "cd".repeat(32));
    assert.equal(await saveHost(database, other, at, now + 60_000), "saved");
    const hosts = await hostsHeardLately(database, now + 60_000);
    const ids = hosts.flatMap((host) => host.servers.map((one) => one.id));
    assert.equal(ids.length, 2);
    assert.equal(ids.filter((id) => id === before).length, 1);
});

test("a server leaves the list by itself and at once when asked", async () => {
    const now = Date.now();
    const at = { address: HOST, place: NOWHERE };
    await saveHost(database, message(), at, now);
    assert.equal((await hostsHeardLately(database, now + 149_000)).length, 1);
    assert.equal((await hostsHeardLately(database, now + 150_000)).length, 0);
    await saveHost(database, message([]), at, now + 20_000);
    const [host] = await hostsHeardLately(database, now + 20_000);
    assert.deepEqual(host.servers, []);
});

test("reports that come too often or from too many machines are refused", async () => {
    assert.equal((await report(message())).status, 200);
    const again = await report(message());
    assert.equal(again.status, 429);
    assert.equal(again.headers.get("retry-after"), "60");
    const secrets = ["01", "02", "03", "04"].map((start) => start.repeat(32));
    const answers = [];
    for (const secret of secrets) answers.push((await report(message([], secret))).status);
    assert.deepEqual(answers, [200, 200, 200, 429]);
});

test("the limits are forgotten after a day", async () => {
    const at = { address: HOST, place: NOWHERE };
    const now = Date.now();
    for (const start of ["01", "02", "03", "04"])
        await saveHost(database, message([], start.repeat(32)), at, now);
    assert.equal(await saveHost(database, message(), at, now + 86_399_000), "full");
    assert.equal(await saveHost(database, message(), at, now + 86_401_000), "saved");
});

const NOWHERE = { delayMs: null, latitude: null, longitude: null };

test("there is room for a limited number of machines", async () => {
    const now = Date.now();
    const answers = [];
    for (let i = 0; i < 41; i++) {
        const secret = String(i).padStart(64, "0");
        const at = { address: `203.0.113.${i}`, place: NOWHERE };
        answers.push(await saveHost(database, message([], secret), at, now));
    }
    assert.equal(answers.filter((answer) => answer === "saved").length, 40);
    assert.equal(answers.at(-1), "full");
    const first = { address: "203.0.113.0", place: NOWHERE };
    const again = message([], "0".repeat(64));
    assert.equal(await saveHost(database, again, first, now + 60_000), "saved");
});

test("quick reports are for changes only, and limited for each day", async () => {
    const at = { address: HOST, place: NOWHERE };
    const midnight = 20_000 * 86_400_000;
    let now = midnight;
    await saveHost(database, message(), at, now);
    assert.equal(await saveHost(database, message(), at, now + 9_000), "too_soon");
    // A machine that shuts down.
    assert.equal(await saveHost(database, message([]), at, now + 1), "saved");
    for (let report = 0; report < 499; report++)
        assert.equal(await saveHost(database, message(), at, (now += 11_000)), "saved");
    assert.equal(await saveHost(database, message(), at, now + 11_000), "too_soon");
    assert.equal(await saveHost(database, message([]), at, now + 11_000), "too_soon");
    assert.equal(await saveHost(database, message(), at, (now += 55_000)), "saved");
    assert.equal(await saveHost(database, message(), at, now + 11_000), "too_soon");
    now = midnight + 86_400_000;
    assert.equal(await saveHost(database, message(), at, now), "saved");
    assert.equal(await saveHost(database, message(), at, now + 11_000), "saved");
});

test("two reports of one machine at once count as one", async () => {
    const at = { address: HOST, place: NOWHERE };
    const now = Date.now();
    await saveHost(database, message(), at, now);
    const both = [1, 2].map(() => saveHost(database, message(), at, now + 60_000));
    assert.deepEqual((await Promise.all(both)).sort(), ["saved", "too_soon"]);
});

test("wrong reports are refused", async () => {
    const wrongServers = [
        { name: "" },
        { name: " \u200b\u202e " },
        { name: "x".repeat(64) },
        { name: 5 },
        { port: 80 },
        { port: 70000 },
        { port: "27930" },
        { local_address: "8.8.8.8" },
        { players: 9 },
        { players: -1 },
        { max_players: 65 },
        { protocol: 1.5 },
        { map: "x".repeat(41) },
        { state: "other" },
        { key: "../main" },
        { extra: 1 },
    ];
    for (const wrong of wrongServers)
        assert.equal((await report(message([server(wrong)]))).status, 400, JSON.stringify(wrong));
    const wrongMessages = [
        "",
        "{",
        "null",
        "[]",
        { ...message(), format: 2 },
        message([server()], "short"),
        message([server(), server()]),
        message([server(), server({ key: "second" })]),
    ];
    for (const wrong of wrongMessages) assert.equal((await report(wrong)).status, 400);
    const many = Array.from({ length: 17 }, (_, i) => server({ key: `s${i}`, port: 27930 + i }));
    assert.equal((await report(message(many))).status, 400);
    assert.equal((await report("x".repeat(9000))).status, 413);
    assert.equal((await listed()).length, 0);
});

test("names are plain text", async () => {
    await report(message([server({ name: " \u202eBad\u0007 <b>name</b>\n" })]));
    assert.equal((await listed())[0].name, "Bad <b>name</b>");
});

test("sixteen servers with long names fit into one report", async () => {
    const many = Array.from({ length: 16 }, (_, i) =>
        server({ key: `s${i}`.padEnd(40, "x"), port: 27930 + i, name: "é".repeat(63) }),
    );
    assert.equal((await report(message(many))).status, 200);
    assert.equal((await listed()).length, 16);
});

test("the ping is estimated from both ends", async () => {
    await report(message());
    assert.equal((await listed(DENVER))[0].ping_estimate_ms, 25);
    const far = (await listed(FRANKFURT))[0].ping_estimate_ms;
    assert.ok(far > 120 && far < 170, String(far));
    assert.equal((await listed({}))[0].ping_estimate_ms, null);
    assert.equal((await listed({ ...DENVER, latitude: null }))[0].ping_estimate_ms, null);
    const same = { delayMs: 0, latitude: 0, longitude: 0 };
    assert.equal(estimatePing(same, same), 5);
});

test("without its database the list says so", async () => {
    env = {};
    assert.equal((await list()).status, 503);
    assert.equal((await report(message())).status, 503);
    assert.equal((await address("0".repeat(32))).status, 503);
    env = { SERVER_LIST_DB: { prepare: () => assert.fail("no database") } };
    assert.equal((await list()).status, 503);
    assert.equal((await report(message())).status, 503);
});
