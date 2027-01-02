// Checks the message in which a machine tells which game servers it runs. Anybody can send
// one, so nothing in it is trusted: the public address, for one, comes from the connection.

export const MAX_BODY_BYTES = 8 * 1024;
const MAX_SERVERS = 16;
const MAX_NAME_LENGTH = 63;
const MAX_MAP_LENGTH = 40;
const STATES = new Set(["waiting", "lobby", "playing"]);
const TOP_KEYS = ["format", "secret", "servers"];
const SERVER_KEYS = [
    "key",
    "name",
    "port",
    "local_address",
    "protocol",
    "game_version",
    "players",
    "max_players",
    "map",
    "state",
];

export class AnnouncementError extends Error {}

function check(isGood, what) {
    if (!isGood) throw new AnnouncementError(what);
}

function hasExactly(value, keys) {
    if (value === null || typeof value !== "object" || Array.isArray(value)) return false;
    return (
        Object.keys(value).length === keys.length && keys.every((key) => Object.hasOwn(value, key))
    );
}

function isCount(value, least, most) {
    return Number.isInteger(value) && value >= least && value <= most;
}

// Control characters, and the invisible ones that turn or hide the text around them.
const UNWANTED_CHARACTERS = /[\p{Cc}\p{Cf}\p{Co}\p{Cs}\p{Zl}\p{Zp}]/gu;

function plainText(value, mostCharacters, what) {
    check(typeof value === "string", what);
    const text = value.replace(UNWANTED_CHARACTERS, "").trim();
    check(text.length <= mostCharacters, what);
    return text;
}

export function isIpv4(text) {
    if (typeof text !== "string") return false;
    const parts = text.split(".");
    return (
        parts.length === 4 && parts.every((part) => /^(0|[1-9]\d{0,2})$/.test(part) && part <= 255)
    );
}

// An address inside a home or office network.
export function isLocalIpv4(text) {
    if (!isIpv4(text)) return false;
    const [first, second] = text.split(".").map(Number);
    return (
        first === 10 ||
        (first === 172 && second >= 16 && second <= 31) ||
        (first === 192 && second === 168)
    );
}

function readServer(entry) {
    check(hasExactly(entry, SERVER_KEYS), "server");
    check(typeof entry.key === "string" && /^[a-z0-9-]{1,40}$/.test(entry.key), "key");
    const name = plainText(entry.name, MAX_NAME_LENGTH, "name");
    check(name.length > 0, "name");
    check(isCount(entry.port, 1024, 65535), "port");
    check(entry.local_address === null || isLocalIpv4(entry.local_address), "local_address");
    check(isCount(entry.protocol, 1, 0xffffffff), "protocol");
    check(isCount(entry.game_version, 0, 0xffffffff), "game_version");
    check(isCount(entry.max_players, 1, 64), "max_players");
    check(isCount(entry.players, 0, entry.max_players), "players");
    check(STATES.has(entry.state), "state");
    return {
        key: entry.key,
        name,
        port: entry.port,
        local_address: entry.local_address,
        protocol: entry.protocol,
        game_version: entry.game_version,
        players: entry.players,
        max_players: entry.max_players,
        map: plainText(entry.map, MAX_MAP_LENGTH, "map"),
        state: entry.state,
    };
}

export function readAnnouncement(text) {
    let body;
    try {
        body = JSON.parse(text);
    } catch {
        throw new AnnouncementError("json");
    }
    check(hasExactly(body, TOP_KEYS), "message");
    check(body.format === 1, "format");
    check(typeof body.secret === "string" && /^[0-9a-f]{64}$/.test(body.secret), "secret");
    check(Array.isArray(body.servers) && body.servers.length <= MAX_SERVERS, "servers");
    const servers = body.servers.map(readServer);
    const hasTwice = (field) => new Set(servers.map((one) => one[field])).size < servers.length;
    check(!hasTwice("key") && !hasTwice("port"), "servers");
    return { secret: body.secret, servers };
}
