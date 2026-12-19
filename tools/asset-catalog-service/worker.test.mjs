import assert from "node:assert/strict";
import test from "node:test";
import worker from "./worker.mjs";

const data = new TextEncoder().encode("authored fixture pack archive");
const path = "/packs/2026-12-05-env-lighting-r1/operation1-textures-1.3.0.mw3pack";
const key = path.slice(1);
const requestedKeys = [];
const env = {
    ASSETS: {
        async fetch(request) {
            return new Response("static:" + new URL(request.url).pathname);
        },
    },
    PACKS: {
        async head(name) {
            requestedKeys.push(name);
            return name === key
                ? { size: data.length, etag: "fixture", httpEtag: '"fixture"' }
                : null;
        },
        async get(name, options) {
            assert.equal(name, key);
            assert.equal(options.onlyIf.etagMatches, "fixture");
            return { body: options.range ? data.slice(options.range.offset) : data };
        },
    },
};
const request = (suffix = path, options) =>
    new Request("https://catalog.example.test" + suffix, options);

test("the signed catalog and other paths still come from static assets", async () => {
    const catalog = await worker.fetch(request("/channels/playtest/catalog.json"), env);
    assert.equal(await catalog.text(), "static:/channels/playtest/catalog.json");
});

test("serves a pack archive with its filename and a strong validator", async () => {
    const result = await worker.fetch(request(), env);
    assert.equal(result.status, 200);
    assert.equal(result.headers.get("ETag"), '"fixture"');
    assert.equal(result.headers.get("Content-Length"), String(data.length));
    assert.equal(
        result.headers.get("Content-Disposition"),
        'attachment; filename="operation1-textures-1.3.0.mw3pack"',
    );
    assert.deepEqual(new Uint8Array(await result.arrayBuffer()), data);
    const head = await worker.fetch(request(path, { method: "HEAD" }), env);
    assert.equal(head.status, 200);
    assert.equal(head.headers.get("Content-Length"), String(data.length));
});

test("only .mw3pack archives directly under one packs/ release folder are reachable", async () => {
    requestedKeys.length = 0;
    for (const target of [
        "/packs",
        "/packs/",
        "/packs/operation1.mw3pack",
        "/packs/2026-10-21-r1/index.html",
        "/packs/2026-10-21-r1/packs.json",
        "/packs/2026-10-21-r1/SHA256SUMS.txt",
        "/packs/a/b/operation1.mw3pack",
        "/packs/r1/..%2Fsecret.mw3pack",
        "/packs/r1/.hidden.mw3pack",
        "/packs/-r1/operation1.mw3pack",
        "/packs/r1/operation1.mw3pack.zip",
        "/packs/r1/operation1.MW3PACK",
    ])
        assert.equal((await worker.fetch(request(target), env)).status, 404, target);
    // None of those reached the bucket.
    assert.deepEqual(requestedKeys, []);
    // A well-formed path whose object doesn't exist is a plain 404.
    assert.equal((await worker.fetch(request("/packs/r1/missing.mw3pack"), env)).status, 404);
    for (const method of ["PUT", "DELETE", "POST", "PATCH", "OPTIONS"])
        assert.equal((await worker.fetch(request(path, { method }), env)).status, 405);
});

test("dot segments are resolved before matching, so they can't leave packs/", async () => {
    requestedKeys.length = 0;
    const escaped = await worker.fetch(request("/packs/r1/../../online-updates/x.mw3pack"), env);
    // URL parsing turns this into /online-updates/x.mw3pack, which goes to static assets.
    assert.equal(await escaped.text(), "static:/online-updates/x.mw3pack");
    const encoded = await worker.fetch(request("/packs/%2e%2e/online-updates.mw3pack"), env);
    assert.equal(await encoded.text(), "static:/online-updates.mw3pack");
    assert.deepEqual(requestedKeys, []);
});

test("strong validator range resume, changed validator restart, and invalid ranges", async () => {
    const resumed = await worker.fetch(
        request(path, { headers: { Range: "bytes=4-", "If-Range": '"fixture"' } }),
        env,
    );
    assert.equal(resumed.status, 206);
    assert.equal(resumed.headers.get("Content-Range"), `bytes 4-${data.length - 1}/${data.length}`);
    assert.equal(resumed.headers.get("Content-Length"), String(data.length - 4));
    assert.deepEqual(new Uint8Array(await resumed.arrayBuffer()), data.slice(4));

    const bare = await worker.fetch(
        request(path, { headers: { Range: "bytes=4-", "If-Range": "fixture" } }),
        env,
    );
    assert.equal(bare.status, 206);

    const weak = await worker.fetch(
        request(path, { headers: { Range: "bytes=4-", "If-Range": 'W/"fixture"' } }),
        env,
    );
    assert.equal(weak.status, 200);

    const restarted = await worker.fetch(
        request(path, { headers: { Range: "bytes=4-", "If-Range": '"old"' } }),
        env,
    );
    assert.equal(restarted.status, 200);
    assert.deepEqual(new Uint8Array(await restarted.arrayBuffer()), data);

    const beyond = await worker.fetch(
        request(path, { headers: { Range: `bytes=${data.length}-` } }),
        env,
    );
    assert.equal(beyond.status, 416);
    assert.equal(beyond.headers.get("Content-Range"), `bytes */${data.length}`);

    // Other range forms aren't supported; they are ignored and the whole body is sent.
    for (const range of ["bytes=0-3", "bytes=-4", "items=0-", "bytes=0-,5-"]) {
        for (const method of ["GET", "HEAD"]) {
            const whole = await worker.fetch(
                request(path, { method, headers: { Range: range } }),
                env,
            );
            assert.equal(whole.status, 200, `${method} ${range}`);
            assert.equal(whole.headers.get("Content-Length"), String(data.length));
            assert.equal(whole.headers.get("Content-Range"), null);
        }
    }
});

test("a replaced object between HEAD and GET is refused", async () => {
    const changed = {
        ...env,
        PACKS: {
            ...env.PACKS,
            async get() {
                return { etag: "other" };
            },
        },
    };
    assert.equal((await worker.fetch(request(), changed)).status, 503);
});
