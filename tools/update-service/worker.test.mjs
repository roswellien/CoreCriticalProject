import assert from "node:assert/strict";
import test from "node:test";
import worker from "./worker.mjs";

const data = new TextEncoder().encode("authored fixture update");
const path = "/mw3/1.0.37/1.0.37.zip";
const env = {
    PUBLIC_OBJECTS: JSON.stringify({
        [path]: { key: "online-updates/mw3/1.0.37/1.0.37.zip", bytes: data.length },
    }),
    UPDATES: {
        async head() {
            return { size: data.length, etag: "fixture", httpEtag: '"fixture"' };
        },
        async get(key, options) {
            assert.equal(key, "online-updates/mw3/1.0.37/1.0.37.zip");
            assert.equal(options.onlyIf.etagMatches, "fixture");
            return { body: options.range ? data.slice(options.range.offset) : data };
        },
    },
};
const request = (suffix = path, options) =>
    new Request("https://updates.example.test" + suffix, options);
test("uses the supplemental binding while keeping the primary routes", async () => {
    const next = "/launcher/1.0.54/1.0.54.zip";
    const routes = {
        ...env,
        PUBLIC_OBJECTS_EXTRA: JSON.stringify({
            [next]: { key: "online-updates/launcher/1.0.54/1.0.54.zip", bytes: data.length },
            [path]: { key: "packs/private.zip", bytes: 0 },
        }),
    };
    assert.equal((await worker.fetch(request(next, { method: "HEAD" }), routes)).status, 200);
    assert.equal((await worker.fetch(request(path, { method: "HEAD" }), routes)).status, 200);
});
test("only approved public update objects are served", async () => {
    const result = await worker.fetch(request(), env);
    assert.equal(result.status, 200);
    assert.deepEqual(new Uint8Array(await result.arrayBuffer()), data);
    for (const target of [
        "/",
        "/packs/anything.mw3pack",
        "/MechWarrior-3.iso",
        "/?key=secret",
        "/mw3/1.0.37/other.zip",
    ])
        assert.equal((await worker.fetch(request(target), env)).status, 404);
    for (const method of ["PUT", "DELETE", "POST", "PATCH", "OPTIONS"])
        assert.equal((await worker.fetch(request(path, { method }), env)).status, 405);
});
test("strong validator range resume, changed validator restart, and invalid ranges", async () => {
    const resumed = await worker.fetch(
        request(path, { headers: { Range: "bytes=4-", "If-Range": '"fixture"' } }),
        env,
    );
    assert.equal(resumed.status, 206);
    assert.equal(resumed.headers.get("Content-Range"), `bytes 4-${data.length - 1}/${data.length}`);
    assert.deepEqual(new Uint8Array(await resumed.arrayBuffer()), data.slice(4));
    const restarted = await worker.fetch(
        request(path, { headers: { Range: "bytes=4-", "If-Range": '"old"' } }),
        env,
    );
    assert.equal(restarted.status, 200);
    assert.deepEqual(new Uint8Array(await restarted.arrayBuffer()), data);
    for (const range of ["bytes=99999-", "bytes=-4", "bytes=0-4,8-10"])
        assert.equal(
            (await worker.fetch(request(path, { headers: { Range: range } }), env)).status,
            416,
        );
});
test("HEAD is bounded; incorrect object size and forbidden allowlist entries fail closed", async () => {
    const result = await worker.fetch(request(path, { method: "HEAD" }), env);
    assert.equal(result.headers.get("Content-Length"), String(data.length));
    assert.equal(await result.text(), "");
    const wrong = {
        ...env,
        PUBLIC_OBJECTS: JSON.stringify({
            [path]: { key: "online-updates/mw3/1.0.37/1.0.37.zip", bytes: 1 },
        }),
    };
    assert.equal((await worker.fetch(request(), wrong)).status, 503);
    const bad = {
        ...env,
        PUBLIC_OBJECTS: JSON.stringify({
            "/packs/private.mw3pack": { key: "packs/private.mw3pack" },
        }),
    };
    assert.equal((await worker.fetch(request("/packs/private.mw3pack"), bad)).status, 503);
});
test("serves both playtest and MW3-RE catalog routes and rejects other channel paths", async () => {
    const legacyCatalog = "/channels/playtest/catalog.json";
    const mw3ReCatalog = "/channels/playtest/mw3-re/catalog.json";
    const otherCatalog = "/channels/playtest/other/catalog.json";
    const catalogBytes = new TextEncoder().encode('{"signed":"fixture"}');
    const catalogEnv = {
        PUBLIC_OBJECTS: JSON.stringify({
            [legacyCatalog]: { key: "online-updates/catalogs/playtest/catalog.json" },
            [mw3ReCatalog]: { key: "online-updates/catalogs/playtest/mw3-re/catalog.json" },
            [otherCatalog]: { key: "online-updates/catalogs/playtest/other/catalog.json" },
        }),
        UPDATES: {
            async head() {
                return { size: catalogBytes.length, etag: "cat", httpEtag: '"cat"' };
            },
            async get(key, options) {
                assert.equal(options.onlyIf.etagMatches, "cat");
                assert.ok(key.startsWith("online-updates/catalogs/playtest/"));
                return { body: catalogBytes };
            },
        },
    };
    for (const route of [legacyCatalog, mw3ReCatalog]) {
        const res = await worker.fetch(request(route), catalogEnv);
        assert.equal(res.status, 200);
        assert.equal(res.headers.get("Content-Type"), "application/json");
        assert.equal(res.headers.get("Cache-Control"), "no-cache, no-store, must-revalidate");
        assert.equal(res.headers.get("Content-Disposition"), null);
    }
    assert.equal((await worker.fetch(request(otherCatalog), catalogEnv)).status, 503);
    assert.equal(
        (await worker.fetch(request("/channels/playtest/mw3-re/extra.json"), catalogEnv)).status,
        404,
    );
});

// A release's routes as the publishing steps write them: the R2 key is the public path
// under "online-updates".
const route = (publicPath) => ({ key: "online-updates" + publicPath, bytes: data.length });
const routesText = (...publicPaths) =>
    JSON.stringify(Object.fromEntries(publicPaths.map((each) => [each, route(each)])));
// Records which R2 key each request read, so a test can tell which binding decided a path.
const recordingBucket = () => {
    const keysRead = [];
    return {
        keysRead,
        async head(key) {
            keysRead.push(key);
            return { size: data.length, etag: "fixture", httpEtag: '"fixture"' };
        },
        async get() {
            return { body: data };
        },
    };
};
const statusOf = async (target, bindings) =>
    (await worker.fetch(request(target, { method: "HEAD" }), bindings)).status;
const older = "/launcher/1.0.54/1.0.54.zip";
const newer = "/launcher/1.0.80/1.0.80.zip";
const newest = "/mw3/1.0.81/1.0.81.mw3update";

test("serves routes listed in further numbered bindings", async () => {
    const bindings = {
        PUBLIC_OBJECTS: routesText(path),
        PUBLIC_OBJECTS_EXTRA: routesText(older),
        PUBLIC_OBJECTS_EXTRA_2: routesText(newer),
        PUBLIC_OBJECTS_EXTRA_3: routesText(newest),
        UPDATES: recordingBucket(),
    };
    for (const target of [path, older, newer, newest])
        assert.equal(await statusOf(target, bindings), 200, target);
    assert.deepEqual(
        bindings.UPDATES.keysRead,
        [path, older, newer, newest].map((each) => "online-updates" + each),
    );
    const body = await worker.fetch(request(newer), bindings);
    assert.deepEqual(new Uint8Array(await body.arrayBuffer()), data);
    assert.equal(await statusOf("/launcher/1.0.82/1.0.82.zip", bindings), 404);
});
test("the earliest binding that lists a path decides it", async () => {
    // Each later binding repeats an earlier path with a different object. The copies point
    // at keys the checks accept, so only the order of the bindings keeps them out.
    const replaced = (publicPath) =>
        JSON.stringify({
            [publicPath]: {
                key: "online-updates/replaced/" + publicPath.split("/").at(-1),
                bytes: data.length,
            },
        });
    const bindings = {
        PUBLIC_OBJECTS: routesText(path),
        PUBLIC_OBJECTS_EXTRA: routesText(older),
        PUBLIC_OBJECTS_EXTRA_2: JSON.stringify({
            ...JSON.parse(replaced(path)),
            ...JSON.parse(replaced(older)),
            [newer]: route(newer),
        }),
        PUBLIC_OBJECTS_EXTRA_3: replaced(newer),
        UPDATES: recordingBucket(),
    };
    for (const target of [path, older, newer])
        assert.equal(await statusOf(target, bindings), 200, target);
    assert.deepEqual(
        bindings.UPDATES.keysRead,
        [path, older, newer].map((each) => "online-updates" + each),
    );
    // An earlier entry that fails the checks is not rescued by a valid later copy.
    const earlierIsInvalid = {
        ...bindings,
        PUBLIC_OBJECTS_EXTRA: JSON.stringify({ [newer]: { key: "packs/private.zip", bytes: 0 } }),
    };
    assert.equal(await statusOf(newer, earlierIsInvalid), 503);
});
test("the binding list ends at the first missing or empty binding", async () => {
    const bucket = recordingBucket();
    // No gap is skipped: a binding after a missing one is never read.
    const gapAfterExtra = {
        PUBLIC_OBJECTS: routesText(path),
        PUBLIC_OBJECTS_EXTRA: routesText(older),
        PUBLIC_OBJECTS_EXTRA_3: routesText(newest),
        UPDATES: bucket,
    };
    assert.equal(await statusOf(newest, gapAfterExtra), 404);
    assert.equal(await statusOf(older, gapAfterExtra), 200);
    const emptyNumberedBinding = { ...gapAfterExtra, PUBLIC_OBJECTS_EXTRA_2: "" };
    assert.equal(await statusOf(newest, emptyNumberedBinding), 404);
    const noExtraBinding = {
        PUBLIC_OBJECTS: routesText(path),
        PUBLIC_OBJECTS_EXTRA_2: routesText(newer),
        UPDATES: bucket,
    };
    assert.equal(await statusOf(newer, noExtraBinding), 404);
    assert.equal(await statusOf(path, noExtraBinding), 200);
    // Without the first binding there is no route list at all, which is a broken
    // configuration and not an empty one.
    const noFirstBinding = { PUBLIC_OBJECTS_EXTRA: routesText(older), UPDATES: bucket };
    assert.equal(await statusOf(older, noFirstBinding), 503);
    assert.equal(await statusOf("/", noFirstBinding), 503);
});
test("malformed binding text fails closed without breaking earlier routes", async () => {
    const bucket = recordingBucket();
    const malformedTexts = ["{not json", "null", "[]", '"text"', "5", "true"];
    for (const malformed of malformedTexts) {
        const brokenNewest = {
            PUBLIC_OBJECTS: routesText(path),
            PUBLIC_OBJECTS_EXTRA: routesText(older),
            PUBLIC_OBJECTS_EXTRA_2: malformed,
            PUBLIC_OBJECTS_EXTRA_3: routesText(newest),
            UPDATES: bucket,
        };
        // Routes decided before the broken binding still work; everything after it is
        // refused as a configuration fault, never reported as "not found".
        assert.equal(await statusOf(path, brokenNewest), 200, malformed);
        assert.equal(await statusOf(older, brokenNewest), 200, malformed);
        assert.equal(await statusOf(newest, brokenNewest), 503, malformed);
        assert.equal(await statusOf("/unlisted", brokenNewest), 503, malformed);
        const brokenFirst = { PUBLIC_OBJECTS: malformed, UPDATES: bucket };
        assert.equal(await statusOf(path, brokenFirst), 503, malformed);
    }
    // A binding set to a value instead of text (a JSON-typed variable) is also refused.
    const notText = {
        PUBLIC_OBJECTS: routesText(path),
        PUBLIC_OBJECTS_EXTRA: { [older]: route(older) },
        UPDATES: bucket,
    };
    assert.equal(await statusOf(older, notText), 503);
    const numberedNotText = {
        PUBLIC_OBJECTS: routesText(path),
        PUBLIC_OBJECTS_EXTRA: routesText(older),
        PUBLIC_OBJECTS_EXTRA_2: { [newer]: route(newer) },
        UPDATES: bucket,
    };
    assert.equal(await statusOf(newer, numberedNotText), 503);
    // An entry must be an object with a text key.
    for (const entry of ["online-updates" + newer, { bytes: data.length }, { key: 7 }, [1]]) {
        const brokenEntry = {
            PUBLIC_OBJECTS: routesText(path),
            PUBLIC_OBJECTS_EXTRA: routesText(older),
            PUBLIC_OBJECTS_EXTRA_2: JSON.stringify({ [newer]: entry }),
            UPDATES: bucket,
        };
        assert.equal(await statusOf(newer, brokenEntry), 503, JSON.stringify(entry));
    }
    assert.deepEqual(
        [...new Set(bucket.keysRead)].sort(),
        [path, older].map((each) => "online-updates" + each).sort(),
    );
});
