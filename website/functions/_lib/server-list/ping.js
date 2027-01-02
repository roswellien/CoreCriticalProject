// A ping for the list before a server is selected. The list does not tell the address, so the
// launcher cannot measure it; this works it out from what Cloudflare knows of both ends.

const EARTH_RADIUS_KM = 6371;
// Light in glass does 200 km in a millisecond: there and back, 100 km. Cables take detours.
const MS_PER_KM = 1.5 / 100;
// Delay to a far-away data centre already holds part of the distance; over this it says more
// about a bad moment of the connection than about the way.
const MOST_DELAY_MS = 1000;

function numberOrNull(value) {
    if (value === null || value === undefined || value === "") return null;
    const number = Number(value);
    return Number.isFinite(number) ? number : null;
}

export function placeOf(request) {
    const cf = request.cf ?? {};
    const delay = numberOrNull(cf.clientTcpRtt) ?? numberOrNull(cf.clientQuicRtt);
    const isUsable = delay !== null && delay >= 0 && delay <= MOST_DELAY_MS;
    return {
        delayMs: isUsable ? Math.round(delay) : null,
        latitude: numberOrNull(cf.latitude),
        longitude: numberOrNull(cf.longitude),
    };
}

function distanceKm(one, other) {
    const radians = (degrees) => (degrees * Math.PI) / 180;
    const latitudeHalf = radians(other.latitude - one.latitude) / 2;
    const longitudeHalf = radians(other.longitude - one.longitude) / 2;
    const part =
        Math.sin(latitudeHalf) ** 2 +
        Math.cos(radians(one.latitude)) *
            Math.cos(radians(other.latitude)) *
            Math.sin(longitudeHalf) ** 2;
    return 2 * EARTH_RADIUS_KM * Math.asin(Math.min(1, Math.sqrt(part)));
}

// In milliseconds, in steps of 5: it is no better than that, and finer steps would say more
// about where the server is. Null when one of the ends is unknown.
export function estimatePing(visitor, host) {
    const isKnown = (place) =>
        place.delayMs !== null && place.latitude !== null && place.longitude !== null;
    if (!isKnown(visitor) || !isKnown(host)) return null;
    const ping = visitor.delayMs + host.delayMs + distanceKm(visitor, host) * MS_PER_KM;
    return Math.max(5, Math.round(ping / 5) * 5);
}
