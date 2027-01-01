import assert from "node:assert/strict";
import test from "node:test";
import approvedPacks from "./approved-packs.json" with { type: "json" };
import defaultWorker, { createWorker } from "./worker.mjs";

const data = new TextEncoder().encode("authored fixture pack archive");
const path = "/packs/2026-12-05-env-lighting-r1/operation1-textures-1.3.0.mw3pack";
const key = path.slice(1);
const fixtureWorker = createWorker({ [key]: [data.length, "fixture"] }, () => {
    throw new Error("public host must never call protected origin fetch");
});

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
const protectedRequest = (suffix, options) =>
    new Request("https://playtest.corecritical.dev" + suffix, options);

const MECH_156_PATH = "/packs/2026-12-23-mechs-r1/mw3-remastered-models-1.5.6.mw3pack";
const MECH_156_KEY = MECH_156_PATH.slice(1);
const MECH_156_SIZE = 1824115632;
const MECH_156_ETAG = "b4994e39e8c37e9a12e97d4bc12c28f8-28";
const MECH_157_PATH = "/packs/2026-12-31-mechs-r1/mw3-remastered-models-1.5.7.mw3pack";
const MECH_157_KEY = MECH_157_PATH.slice(1);
const MECH_157_SIZE = 1824114650;
const MECH_157_ETAG = "89bd10a60b897bcd1431236e2942848f-28";

test("the signed catalog and other paths still come from static assets", async () => {
    const catalog = await fixtureWorker.fetch(request("/channels/playtest/catalog.json"), env);
    assert.equal(await catalog.text(), "static:/channels/playtest/catalog.json");
});

test("serves a pack archive with its filename and a strong validator", async () => {
    const result = await fixtureWorker.fetch(request(), env);
    assert.equal(result.status, 200);
    assert.equal(result.headers.get("ETag"), '"fixture"');
    assert.equal(result.headers.get("Content-Length"), String(data.length));
    assert.equal(
        result.headers.get("Content-Disposition"),
        'attachment; filename="operation1-textures-1.3.0.mw3pack"',
    );
    assert.deepEqual(new Uint8Array(await result.arrayBuffer()), data);
    const head = await fixtureWorker.fetch(request(path, { method: "HEAD" }), env);
    assert.equal(head.status, 200);
    assert.equal(head.headers.get("Content-Length"), String(data.length));
});

test("only approved .mw3pack archives directly under one packs/ release folder are reachable", async () => {
    requestedKeys.length = 0;
    for (const target of [
        "/packs",
        "/packs/",
        "/PACKS/2026-12-05-env-lighting-r1/operation1-textures-1.3.0.mw3pack",
        "/%70acks/2026-12-05-env-lighting-r1/operation1-textures-1.3.0.mw3pack",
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
        "/packs/r1/missing.mw3pack",
    ]) {
        const res = await fixtureWorker.fetch(request(target), env);
        assert.equal(res.status, 404, target);
        assert.equal(res.headers.get("Cache-Control"), "no-store", target);
    }
    // None of those reached the bucket.
    assert.deepEqual(requestedKeys, []);
    for (const method of ["PUT", "DELETE", "POST", "PATCH", "OPTIONS"])
        assert.equal((await fixtureWorker.fetch(request(path, { method }), env)).status, 405);
});

test("dot segments are resolved before matching, so they can't leave packs/", async () => {
    requestedKeys.length = 0;
    const escaped = await fixtureWorker.fetch(
        request("/packs/r1/../../online-updates/x.mw3pack"),
        env,
    );
    // URL parsing turns this into /online-updates/x.mw3pack, which goes to static assets.
    assert.equal(await escaped.text(), "static:/online-updates/x.mw3pack");
    const encoded = await fixtureWorker.fetch(request("/packs/%2e%2e/online-updates.mw3pack"), env);
    assert.equal(await encoded.text(), "static:/online-updates.mw3pack");
    assert.deepEqual(requestedKeys, []);
});

test("strong validator range resume, changed validator restart, and invalid ranges", async () => {
    const resumed = await fixtureWorker.fetch(
        request(path, { headers: { Range: "bytes=4-", "If-Range": '"fixture"' } }),
        env,
    );
    assert.equal(resumed.status, 206);
    assert.equal(resumed.headers.get("Content-Range"), `bytes 4-${data.length - 1}/${data.length}`);
    assert.equal(resumed.headers.get("Content-Length"), String(data.length - 4));
    assert.deepEqual(new Uint8Array(await resumed.arrayBuffer()), data.slice(4));

    const bare = await fixtureWorker.fetch(
        request(path, { headers: { Range: "bytes=4-", "If-Range": "fixture" } }),
        env,
    );
    assert.equal(bare.status, 206);

    const weak = await fixtureWorker.fetch(
        request(path, { headers: { Range: "bytes=4-", "If-Range": 'W/"fixture"' } }),
        env,
    );
    assert.equal(weak.status, 200);

    const restarted = await fixtureWorker.fetch(
        request(path, { headers: { Range: "bytes=4-", "If-Range": '"old"' } }),
        env,
    );
    assert.equal(restarted.status, 200);
    assert.deepEqual(new Uint8Array(await restarted.arrayBuffer()), data);

    const beyond = await fixtureWorker.fetch(
        request(path, { headers: { Range: `bytes=${data.length}-` } }),
        env,
    );
    assert.equal(beyond.status, 416);
    assert.equal(beyond.headers.get("Content-Range"), `bytes */${data.length}`);

    // Other range forms aren't supported; they are ignored and the whole body is sent.
    for (const range of ["bytes=0-3", "bytes=-4", "items=0-", "bytes=0-,5-"]) {
        for (const method of ["GET", "HEAD"]) {
            const whole = await fixtureWorker.fetch(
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
    const res = await fixtureWorker.fetch(request(), changed);
    assert.equal(res.status, 503);
    assert.equal(res.headers.get("Cache-Control"), "no-store");
});

test("a replaced object with wrong ETag or size on HEAD is refused before GET", async () => {
    let getCalls = 0;
    for (const headObj of [
        { size: data.length, etag: "tampered", httpEtag: '"tampered"' },
        { size: data.length + 1, etag: "fixture", httpEtag: '"fixture"' },
    ]) {
        const tamperedEnv = {
            ...env,
            PACKS: {
                async head() {
                    return headObj;
                },
                async get() {
                    getCalls++;
                    return { body: data };
                },
            },
        };
        const res = await fixtureWorker.fetch(request(), tamperedEnv);
        assert.equal(res.status, 503);
        assert.equal(res.headers.get("Cache-Control"), "no-store");
    }
    assert.equal(getCalls, 0);
});

test("real default export enforces reviewed approved-packs.json pins including 1.5.6", async () => {
    assert.equal(Object.keys(approvedPacks).length, 39);
    assert.deepEqual(approvedPacks[MECH_156_KEY], [MECH_156_SIZE, MECH_156_ETAG]);

    const headCalls = [];
    const getCalls = [];
    const realEnv = {
        ASSETS: env.ASSETS,
        PACKS: {
            async head(name) {
                headCalls.push(name);
                if (name === MECH_156_KEY) {
                    return {
                        size: MECH_156_SIZE,
                        etag: MECH_156_ETAG,
                        httpEtag: `"${MECH_156_ETAG}"`,
                    };
                }
                if (name === "packs/2026-10-21-r2/hud-1.0.0.mw3pack") {
                    return {
                        size: 26130,
                        etag: "c51eea3f72d104dfd991ea1d50d79cf8",
                        httpEtag: '"c51eea3f72d104dfd991ea1d50d79cf8"',
                    };
                }
                return null;
            },
            async get(name, options) {
                getCalls.push({ name, options });
                return { body: new Uint8Array([1, 2, 3]) };
            },
        },
    };

    const head156 = await defaultWorker.fetch(request(MECH_156_PATH, { method: "HEAD" }), realEnv);
    assert.equal(head156.status, 200);
    assert.equal(head156.headers.get("Content-Length"), String(MECH_156_SIZE));
    assert.equal(head156.headers.get("ETag"), `"${MECH_156_ETAG}"`);

    const get156 = await defaultWorker.fetch(request(MECH_156_PATH), realEnv);
    assert.equal(get156.status, 200);
    assert.equal(getCalls.length, 1);
    assert.equal(getCalls[0].options.onlyIf.etagMatches, MECH_156_ETAG);

    // Historical immutable archive remains deliverable.
    const hist = await defaultWorker.fetch(
        request("/packs/2026-10-21-r2/hud-1.0.0.mw3pack", { method: "HEAD" }),
        realEnv,
    );
    assert.equal(hist.status, 200);
    assert.equal(hist.headers.get("Content-Length"), "26130");

    // 1.5.7 in the wrong folder and unrelated names are denied 404 before touching R2.
    headCalls.length = 0;
    for (const blocked of [
        "/packs/2026-12-23-mechs-r1/mw3-remastered-models-1.5.7.mw3pack",
        "/packs/2026-12-24-mechs-r1/mw3-remastered-models-1.5.7.mw3pack",
        "/packs/2026-12-23-mechs-r1/unrelated.mw3pack",
    ]) {
        const res = await defaultWorker.fetch(request(blocked), realEnv);
        assert.equal(res.status, 404, blocked);
        assert.equal(res.headers.get("Cache-Control"), "no-store", blocked);
    }
    assert.deepEqual(headCalls, []);

    // Replacement at the 1.5.6 key with wrong ETag or size is refused before GET.
    let tamperedGets = 0;
    const tampered156Env = {
        ASSETS: env.ASSETS,
        PACKS: {
            async head() {
                return { size: MECH_156_SIZE, etag: "00000000000000000000000000000000-28" };
            },
            async get() {
                tamperedGets++;
                return { body: new Uint8Array([9]) };
            },
        },
    };
    const replaced = await defaultWorker.fetch(request(MECH_156_PATH), tampered156Env);
    assert.equal(replaced.status, 503);
    assert.equal(replaced.headers.get("Cache-Control"), "no-store");
    assert.equal(tamperedGets, 0);
});

test("protected host forwards unrelated paths and allowed /packs listings without touching bindings", async () => {
    const forwarded = [];
    const protectedWorker = createWorker(approvedPacks, async (req) => {
        forwarded.push({ url: req.url, method: req.method, cookie: req.headers.get("Cookie") });
        return new Response("origin:" + new URL(req.url).pathname);
    });
    const forbiddenEnv = {
        ASSETS: {
            fetch() {
                throw new Error("protected host must never touch ASSETS");
            },
        },
        PACKS: {
            head() {
                throw new Error("protected host must never touch PACKS");
            },
            get() {
                throw new Error("protected host must never touch PACKS");
            },
        },
    };

    for (const target of [
        "/",
        "/installers/CoreCritical-Setup-1.0.70.exe",
        "/tools/mod-tools.zip?dl=1&v=2",
        "/cdn-cgi/access/login",
        "/packs",
        "/packs/",
        "/packs/index.html",
        "/packs/2026-10-21-r1/",
        "/packs/2026-10-21-r1/index.html",
        "/packs/2026-10-21-r1/packs.json",
        "/packs/2026-10-21-r1/SHA256SUMS.txt",
    ]) {
        const res = await protectedWorker.fetch(
            protectedRequest(target, { headers: { Cookie: "CF_Authorization=token" } }),
            forbiddenEnv,
        );
        assert.equal(res.status, 200, target);
        assert.equal(await res.text(), "origin:" + new URL("https://x" + target).pathname, target);
    }
    assert.equal(forwarded.length, 11);
    assert.equal(
        forwarded[2].url,
        "https://playtest.corecritical.dev/tools/mod-tools.zip?dl=1&v=2",
    );
    assert.equal(forwarded[2].cookie, "CF_Authorization=token");
});

test("protected host denies unknown archives, arbitrary /packs names, aliases, traversal, and .mw3pack outside /packs", async () => {
    let originCalls = 0;
    const protectedWorker = createWorker(approvedPacks, async () => {
        originCalls++;
        return new Response("should not reach origin");
    });

    for (const blocked of [
        "/packs/2026-12-23-mechs-r1/mw3-remastered-models-1.5.7.mw3pack",
        "/packs/2026-12-23-mechs-r1/arbitrary.bin",
        "/packs/arbitrary-file",
        "/packs/evil.mw3pack",
        "/packs/evil.mw3pack/",
        "/packs/2026-10-21-r1/INDEX.HTML",
        "/packs/2026-10-21-r1/packs.json/",
        "/packs/2026-10-21-r1/sha256sums.txt",
        "/packs/a/b/index.html",
        "/PACKS/2026-12-23-mechs-r1/mw3-remastered-models-1.5.6.mw3pack",
        "/%70acks/2026-12-23-mechs-r1/mw3-remastered-models-1.5.6.mw3pack",
        "/packs/2026-12-23-mechs-r1/%6dw3-remastered-models-1.5.6.mw3pack",
        "/packs/2026-12-23-mechs-r1/mw3-remastered-models-1.5.6.MW3PACK",
        "/packs/2026-12-23-mechs-r1/mw3-remastered-models-1.5.6.mw3pack.bak",
        "/packs/2026-12-23-mechs-r1/mw3-remastered-models-1.5.6.mw3pack/",
        "/packs//2026-12-23-mechs-r1/mw3-remastered-models-1.5.6.mw3pack",
        "//packs/2026-12-23-mechs-r1/mw3-remastered-models-1.5.6.mw3pack",
        "/uploads/mw3-remastered-models-1.5.7.mw3pack",
        "/uploads/mw3-remastered-models-1.5.7.MW3PACK",
        "/uploads/mw3-remastered-models-1.5.7.%6dw3pack",
        "/uploads/mw3-remastered-models-1.5.7.mw3pack.zip",
        "/installers/..%2fpacks/2026-12-23-mechs-r1/mw3-remastered-models-1.5.7.mw3pack",
        "/installers/%252e%252e/packs/2026-10-21-r1/index.html",
        "/packs/r1/%ZZinvalid",
    ]) {
        const res = await protectedWorker.fetch(protectedRequest(blocked), {});
        assert.equal(res.status, 404, blocked);
        assert.equal(res.headers.get("Cache-Control"), "no-store", blocked);
    }
    assert.equal(originCalls, 0);

    // Non-GET/HEAD on an approved protected archive is 405 before origin.
    for (const method of ["PUT", "POST", "DELETE", "PATCH"]) {
        const res = await protectedWorker.fetch(protectedRequest(MECH_156_PATH, { method }), {});
        assert.equal(res.status, 405, method);
        assert.equal(res.headers.get("Allow"), "GET, HEAD");
        assert.equal(res.headers.get("Cache-Control"), "no-store");
    }
    assert.equal(originCalls, 0);
});

test("protected host verifies approved 200/206 responses, preserves Access redirects/errors, and never buffers", async () => {
    let seenRedirectMode = null;
    let nextResponse = null;
    const protectedWorker = createWorker(approvedPacks, async (req) => {
        seenRedirectMode = req.redirect;
        return nextResponse();
    });

    // Valid 200 GET and HEAD for real 1.5.6 pin.
    nextResponse = () =>
        new Response("streamed", {
            status: 200,
            headers: {
                ETag: `"${MECH_156_ETAG}"`,
                "Content-Length": String(MECH_156_SIZE),
            },
        });
    const ok200 = await protectedWorker.fetch(protectedRequest(MECH_156_PATH), {});
    assert.equal(ok200.status, 200);
    assert.equal(seenRedirectMode, "manual");
    assert.equal(await ok200.text(), "streamed");

    nextResponse = () =>
        new Response(null, {
            status: 200,
            headers: {
                ETag: `"${MECH_156_ETAG}"`,
                "Content-Length": String(MECH_156_SIZE),
            },
        });
    const okHead = await protectedWorker.fetch(
        protectedRequest(MECH_156_PATH, { method: "HEAD" }),
        {},
    );
    assert.equal(okHead.status, 200);

    // Valid 206 Partial Content verified by ETag and total Content-Range.
    nextResponse = () =>
        new Response("part", {
            status: 206,
            headers: {
                ETag: `"${MECH_156_ETAG}"`,
                "Content-Range": `bytes 0-3/${MECH_156_SIZE}`,
                "Content-Length": "4",
            },
        });
    const ok206 = await protectedWorker.fetch(
        protectedRequest(MECH_156_PATH, { headers: { Range: "bytes=0-3" } }),
        {},
    );
    assert.equal(ok206.status, 206);
    assert.equal(await ok206.text(), "part");

    // Access redirect (302) and Access/origin errors (403, 404, 416) are preserved without following.
    nextResponse = () =>
        new Response(null, {
            status: 302,
            headers: { Location: "https://corecritical.cloudflareaccess.com/cdn-cgi/access/login" },
        });
    const accessRedirect = await protectedWorker.fetch(protectedRequest(MECH_156_PATH), {});
    assert.equal(accessRedirect.status, 302);
    assert.equal(
        accessRedirect.headers.get("Location"),
        "https://corecritical.cloudflareaccess.com/cdn-cgi/access/login",
    );

    for (const status of [401, 403, 404, 416]) {
        nextResponse = () => new Response("err", { status });
        const errRes = await protectedWorker.fetch(protectedRequest(MECH_156_PATH), {});
        assert.equal(errRes.status, status);
    }

    // Tampered responses (wrong ETag, weak ETag, wrong size, wrong 206 total) are rejected 503
    // and cancel the stream without pulling/buffering bytes.
    const badHeadersList = [
        { status: 200, headers: { ETag: '"wrong"', "Content-Length": String(MECH_156_SIZE) } },
        {
            status: 200,
            headers: { ETag: `W/"${MECH_156_ETAG}"`, "Content-Length": String(MECH_156_SIZE) },
        },
        {
            status: 200,
            headers: { ETag: `"${MECH_156_ETAG}"`, "Content-Length": String(MECH_156_SIZE + 1) },
        },
        { status: 200, headers: { ETag: `"${MECH_156_ETAG}"` } },
        {
            status: 206,
            headers: {
                ETag: `"${MECH_156_ETAG}"`,
                "Content-Range": `bytes 0-3/${MECH_156_SIZE + 1}`,
                "Content-Length": "4",
            },
        },
        {
            status: 206,
            headers: {
                ETag: '"wrong"',
                "Content-Range": `bytes 0-3/${MECH_156_SIZE}`,
                "Content-Length": "4",
            },
        },
    ];
    for (const spec of badHeadersList) {
        let pulled = false;
        let cancelled = false;
        nextResponse = () =>
            new Response(
                new ReadableStream(
                    {
                        pull() {
                            pulled = true;
                        },
                        cancel() {
                            cancelled = true;
                        },
                    },
                    { highWaterMark: 0 },
                ),
                spec,
            );
        const rejected = await protectedWorker.fetch(protectedRequest(MECH_156_PATH), {});
        assert.equal(rejected.status, 503);
        assert.equal(rejected.headers.get("Cache-Control"), "no-store");
        assert.equal(pulled, false);
        assert.equal(cancelled, true);
    }
});

test("protected nonpack pass-throughs block .mw3pack Content-Disposition without buffering and keep redirects manual", async () => {
    let seenRedirectMode = null;
    let nextResponse = null;
    const protectedWorker = createWorker(approvedPacks, async (req) => {
        seenRedirectMode = req.redirect;
        return nextResponse();
    });

    const blockedDispositions = [
        'attachment; filename="new.mw3pack"',
        'inline; filename="NEW.MW3PACK"',
        "attachment; filename*=UTF-8''new%2Emw3pack",
        "attachment; filename*=UTF-8''new%252Emw3pack",
        "attachment; filename*=UTF-8''new.%6dw3pack",
        "attachment; filename=\"safe.zip\"; filename*=UTF-8''new%2Emw3pack",
        'attachment; filename="safe.zip"; filename="new.mw3pack"',
        "attachment; filename=\"100% real.zip\"; filename*=UTF-8''new%2Emw3pack",
        'attachment; filename="new\\.mw3pack"',
        'attachment; filename="dir/new.mw3pack"',
        "attachment; filename*=UTF-8''new%ZZ%2emw3pack",
        "attachment; filename=\"safe.zip\"; filename*=UTF-8''new%ZZ.zip",
    ];

    for (const target of ["/packs/2026-10-21-r1/packs.json", "/tools/mod-tools.zip"]) {
        for (const disposition of blockedDispositions) {
            let pulled = false;
            let cancelled = false;
            seenRedirectMode = null;
            nextResponse = () =>
                new Response(
                    new ReadableStream(
                        {
                            pull() {
                                pulled = true;
                            },
                            cancel() {
                                cancelled = true;
                            },
                        },
                        { highWaterMark: 0 },
                    ),
                    {
                        status: 200,
                        headers: { "Content-Disposition": disposition },
                    },
                );
            const res = await protectedWorker.fetch(protectedRequest(target), {});
            assert.equal(seenRedirectMode, "manual", `${target} ${disposition}`);
            assert.equal(res.status, 503, `${target} ${disposition}`);
            assert.equal(res.headers.get("Cache-Control"), "no-store", `${target} ${disposition}`);
            assert.equal(pulled, false, `${target} ${disposition}`);
            assert.equal(cancelled, true, `${target} ${disposition}`);
        }
    }

    // Preserve Access redirects and origin errors on both pass-throughs.
    for (const target of [
        "/packs/2026-10-21-r1/index.html",
        "/installers/CoreCritical-Setup-1.0.70.exe",
    ]) {
        seenRedirectMode = null;
        nextResponse = () =>
            new Response(null, {
                status: 302,
                headers: {
                    Location: "https://corecritical.cloudflareaccess.com/cdn-cgi/access/login",
                },
            });
        const redirectRes = await protectedWorker.fetch(protectedRequest(target), {});
        assert.equal(seenRedirectMode, "manual", target);
        assert.equal(redirectRes.status, 302, target);

        nextResponse = () => new Response("denied", { status: 403 });
        const errRes = await protectedWorker.fetch(protectedRequest(target), {});
        assert.equal(errRes.status, 403, target);
    }

    // Preserve normal attachment names including spaces, literal percent, installers, and tools.
    for (const [target, disposition] of [
        [
            "/installers/CoreCritical-Setup-1.0.70.exe",
            'attachment; filename="CoreCritical-Setup-1.0.70.exe"',
        ],
        ["/tools/mod-tools.zip", 'attachment; filename="mod-tools 100% ready.zip"'],
        [
            "/tools/mod-tools.zip",
            "attachment; filename=\"mod-tools.zip\"; filename*=UTF-8''mod-tools%20100%25.zip",
        ],
        ["/packs/2026-10-21-r1/packs.json", 'inline; filename="packs.json"'],
    ]) {
        nextResponse = () =>
            new Response("ok", {
                status: 200,
                headers: { "Content-Disposition": disposition },
            });
        const okRes = await protectedWorker.fetch(protectedRequest(target), {});
        assert.equal(okRes.status, 200, `${target} ${disposition}`);
        assert.equal(okRes.headers.get("Content-Disposition"), disposition);
        assert.equal(await okRes.text(), "ok");
    }
});

test("protected host permits unrelated paths with escaped dots or literal percent while blocking malformed pack/traversal aliases", async () => {
    const forwarded = [];
    const protectedWorker = createWorker(approvedPacks, async (req) => {
        forwarded.push(new URL(req.url).pathname);
        return new Response("origin:" + new URL(req.url).pathname);
    });

    for (const allowed of [
        "/tools/mod-tools%2Ezip",
        "/tools/100%25.zip",
        "/tools/v1%2E0%2E70-100%25.zip",
    ]) {
        const res = await protectedWorker.fetch(protectedRequest(allowed), {});
        assert.equal(res.status, 200, allowed);
        assert.equal(await res.text(), "origin:" + allowed, allowed);
    }
    assert.deepEqual(forwarded, [
        "/tools/mod-tools%2Ezip",
        "/tools/100%25.zip",
        "/tools/v1%2E0%2E70-100%25.zip",
    ]);

    forwarded.length = 0;
    for (const blocked of [
        "/tools/100%25/%252e%252e/packs/2026-10-21-r1/index.html",
        "/tools/%ZZ/..%2fpacks/2026-10-21-r1/index.html",
        "/uploads/100%25%252emw3pack",
        "/uploads/%ZZ%2emw3pack",
        "/tools/..%5cpacks/2026-10-21-r1/index.html",
        // URL normalizes a single encoded dot segment before the Worker sees it.
        "/tools/%2e%2e/packs/unlisted/new.mw3pack",
        "/tools/%252e%252e/secret",
    ]) {
        const res = await protectedWorker.fetch(protectedRequest(blocked), {});
        assert.equal(res.status, 404, blocked);
        assert.equal(res.headers.get("Cache-Control"), "no-store", blocked);
    }
    assert.deepEqual(forwarded, []);
});

test("protected setup downloads admit only the two exact pinned objects", async () => {
    const files = [
        ["/packs/2026-10-21-r1/MechWarrior-3.iso", 545073152, "ec2785cb1646833dcc4594f365c5cf98-9"],
        ["/packs/2026-10-21-r1/mw3v12.exe", 6335192, "63bc6d69001e4ab44d8e546f6b978fa9"],
    ];
    let calls = 0;
    let response;
    const worker = createWorker({}, async (req) => {
        calls++;
        assert.equal(req.redirect, "manual");
        assert.equal(req.headers.get("Cookie"), "CF_Authorization=fixture");
        assert.ok(files.some(([path]) => new URL(req.url).pathname === path));
        return response();
    });
    const noBindings = {
        ASSETS: {
            fetch() {
                throw new Error("must not expose static assets");
            },
        },
        PACKS: {
            head() {
                throw new Error("must not expose bucket");
            },
            get() {
                throw new Error("must not expose bucket");
            },
        },
    };
    const call = (path, opts = {}) =>
        worker.fetch(
            protectedRequest(path, {
                ...opts,
                headers: { Cookie: "CF_Authorization=fixture", ...opts.headers },
            }),
            noBindings,
        );
    for (const [path, size, etag] of files) {
        const headers = { "Content-Length": String(size), ETag: '"' + etag + '"' };
        response = () => new Response(null, { status: 200, headers });
        const head = await call(path, { method: "HEAD" });
        assert.equal(head.status, 200, path);
        assert.equal(head.headers.get("Content-Length"), String(size));
        assert.equal((await call(path)).status, 200);
        response = () =>
            new Response(null, {
                status: 206,
                headers: {
                    ETag: '"' + etag + '"',
                    "Content-Range": "bytes 0-3/" + size,
                    "Content-Length": "4",
                },
            });
        assert.equal((await call(path, { headers: { Range: "bytes=0-3" } })).status, 206);
        response = () =>
            new Response(null, {
                status: 302,
                headers: { Location: "https://access.example.test/login" },
            });
        const redirect = await call(path);
        assert.equal(redirect.status, 302);
        assert.equal(redirect.headers.get("Location"), "https://access.example.test/login");
        response = () => new Response(null, { status: 403 });
        assert.equal((await call(path)).status, 403);
        for (const invalid of [
            { ...headers, ETag: '"changed"' },
            { ...headers, "Content-Length": String(size - 1) },
            { ...headers, "Content-Disposition": 'attachment; filename="hidden.mw3pack"' },
        ]) {
            response = () => new Response(null, { status: 200, headers: invalid });
            const refused = await call(path);
            assert.equal(refused.status, 503);
            assert.equal(refused.headers.get("Cache-Control"), "no-store");
        }
        response = () =>
            new Response(null, {
                status: 206,
                headers: {
                    ETag: '"' + etag + '"',
                    "Content-Range": "bytes 0-3/" + (size - 1),
                    "Content-Length": "4",
                },
            });
        assert.equal((await call(path, { headers: { Range: "bytes=0-3" } })).status, 503);
        const before = calls;
        assert.equal((await call(path, { method: "POST" })).status, 405);
        assert.equal((await worker.fetch(request(path), noBindings)).status, 404);
        assert.equal(calls, before);
    }
    const before = calls;
    for (const path of [
        "/packs/2026-10-21-r1/other.iso",
        "/packs/2026-10-21-r2/MechWarrior-3.iso",
        "/packs/2026-10-21-r1/mechwarrior-3.iso",
        "/packs/2026-10-21-r1/%4dechWarrior-3.iso",
        "/packs/2026-10-21-r1/mw3v12.exe/",
        "/packs/2026-10-21-r1/mw3v12.exe.mw3pack",
    ]) {
        assert.equal((await call(path)).status, 404, path);
    }
    assert.equal(calls, before);
});

test("public host serves 1.5.7 only at its exact path, size, and ETag", async () => {
    assert.deepEqual(approvedPacks[MECH_157_KEY], [MECH_157_SIZE, MECH_157_ETAG]);

    const getCalls = [];
    let stored = { size: MECH_157_SIZE, etag: MECH_157_ETAG };
    const publicEnv = {
        ASSETS: {
            async fetch() {
                throw new Error("pack requests must never reach static assets");
            },
        },
        PACKS: {
            async head() {
                return { ...stored, httpEtag: `"${stored.etag}"` };
            },
            async get(name, options) {
                getCalls.push({ name, options });
                return { body: new Uint8Array([1, 2, 3]) };
            },
        },
    };
    const call = (target, options) => defaultWorker.fetch(request(target, options), publicEnv);

    const head = await call(MECH_157_PATH, { method: "HEAD" });
    assert.equal(head.status, 200);
    assert.equal(head.headers.get("Content-Length"), String(MECH_157_SIZE));
    assert.equal(head.headers.get("ETag"), `"${MECH_157_ETAG}"`);

    assert.equal((await call(MECH_157_PATH)).status, 200);
    const resumed = await call(MECH_157_PATH, {
        headers: { Range: `bytes=${MECH_157_SIZE - 3}-`, "If-Range": `"${MECH_157_ETAG}"` },
    });
    assert.equal(resumed.status, 206);
    assert.equal(
        resumed.headers.get("Content-Range"),
        `bytes ${MECH_157_SIZE - 3}-${MECH_157_SIZE - 1}/${MECH_157_SIZE}`,
    );
    assert.equal(getCalls.length, 2);
    for (const { name, options } of getCalls) {
        assert.equal(name, MECH_157_KEY);
        assert.equal(options.onlyIf.etagMatches, MECH_157_ETAG);
    }

    // Other names beside the archive stay refused, even if such an object exists in R2.
    getCalls.length = 0;
    for (const blocked of [
        "/packs/2026-12-31-mechs-r1/mw3-remastered-models-1.5.8.mw3pack",
        "/packs/2026-12-31-mechs-r1/mw3-remastered-models-1.5.6.mw3pack",
        "/packs/2026-12-31-mechs-r1/mw3-remastered-models-1.5.7.MW3PACK",
        "/packs/2026-12-31-mechs-r1/index.html",
        "/packs/2026-12-31-mechs-r2/mw3-remastered-models-1.5.7.mw3pack",
    ]) {
        const res = await call(blocked);
        assert.equal(res.status, 404, blocked);
        assert.equal(res.headers.get("Cache-Control"), "no-store", blocked);
    }

    for (const tampered of [
        { size: MECH_157_SIZE + 1, etag: MECH_157_ETAG },
        { size: MECH_157_SIZE, etag: "00000000000000000000000000000000-28" },
    ]) {
        stored = tampered;
        for (const method of ["GET", "HEAD"]) {
            const res = await call(MECH_157_PATH, { method });
            assert.equal(res.status, 503, `${method} ${JSON.stringify(tampered)}`);
            assert.equal(res.headers.get("Cache-Control"), "no-store");
        }
    }
    assert.equal(getCalls.length, 0);
});

test("protected host serves pinned 1.5.7 with Access origin checks and rejects tampered ETag or size", async () => {
    let seenRedirectMode = null;
    let seenCookie = null;
    let nextResponse = null;
    const protectedWorker = createWorker(approvedPacks, async (req) => {
        seenRedirectMode = req.redirect;
        seenCookie = req.headers.get("Cookie");
        return nextResponse();
    });
    const forbiddenEnv = {
        ASSETS: {
            fetch() {
                throw new Error("protected host must never touch ASSETS");
            },
        },
        PACKS: {
            head() {
                throw new Error("protected host must never touch PACKS");
            },
            get() {
                throw new Error("protected host must never touch PACKS");
            },
        },
    };
    const call157 = (opts = {}, suffix = MECH_157_PATH) =>
        protectedWorker.fetch(
            protectedRequest(suffix, {
                ...opts,
                headers: { Cookie: "CF_Authorization=token", ...opts.headers },
            }),
            forbiddenEnv,
        );

    nextResponse = () =>
        new Response("streamed-157", {
            status: 200,
            headers: {
                ETag: `"${MECH_157_ETAG}"`,
                "Content-Length": String(MECH_157_SIZE),
                "Content-Disposition": 'attachment; filename="mw3-remastered-models-1.5.7.mw3pack"',
            },
        });
    const okGet = await call157();
    assert.equal(okGet.status, 200);
    assert.equal(seenRedirectMode, "manual");
    assert.equal(seenCookie, "CF_Authorization=token");
    assert.equal(await okGet.text(), "streamed-157");

    nextResponse = () =>
        new Response(null, {
            status: 200,
            headers: {
                ETag: `"${MECH_157_ETAG}"`,
                "Content-Length": String(MECH_157_SIZE),
            },
        });
    const okHead = await call157({ method: "HEAD" });
    assert.equal(okHead.status, 200);
    assert.equal(okHead.headers.get("Content-Length"), String(MECH_157_SIZE));

    nextResponse = () =>
        new Response("part", {
            status: 206,
            headers: {
                ETag: `"${MECH_157_ETAG}"`,
                "Content-Range": `bytes 0-3/${MECH_157_SIZE}`,
                "Content-Length": "4",
            },
        });
    const okRange = await call157({ headers: { Range: "bytes=0-3" } });
    assert.equal(okRange.status, 206);
    assert.equal(await okRange.text(), "part");

    // Access redirect and origin errors remain untouched.
    nextResponse = () =>
        new Response(null, {
            status: 302,
            headers: { Location: "https://corecritical.cloudflareaccess.com/cdn-cgi/access/login" },
        });
    const redirectRes = await call157();
    assert.equal(redirectRes.status, 302);

    for (const status of [401, 403, 404, 416]) {
        nextResponse = () => new Response("err", { status });
        const errRes = await call157();
        assert.equal(errRes.status, status);
    }

    // Non-GET/HEAD methods are denied before origin.
    let originCalled = false;
    const methodCheckWorker = createWorker(approvedPacks, async () => {
        originCalled = true;
        return new Response("unexpected");
    });
    for (const method of ["PUT", "POST", "DELETE", "PATCH"]) {
        const res = await methodCheckWorker.fetch(
            protectedRequest(MECH_157_PATH, { method }),
            forbiddenEnv,
        );
        assert.equal(res.status, 405, method);
        assert.equal(res.headers.get("Allow"), "GET, HEAD");
    }
    assert.equal(originCalled, false);

    // Tampered ETag/size responses are rejected 503 without pulling/buffering the body.
    const badSpecs = [
        { status: 200, headers: { ETag: '"wrong-etag"', "Content-Length": String(MECH_157_SIZE) } },
        {
            status: 200,
            headers: { ETag: `W/"${MECH_157_ETAG}"`, "Content-Length": String(MECH_157_SIZE) },
        },
        {
            status: 200,
            headers: { ETag: `"${MECH_157_ETAG}"`, "Content-Length": String(MECH_157_SIZE + 1) },
        },
        { status: 200, headers: { ETag: `"${MECH_157_ETAG}"` } },
        {
            status: 206,
            headers: {
                ETag: `"${MECH_157_ETAG}"`,
                "Content-Range": `bytes 0-3/${MECH_157_SIZE - 1}`,
                "Content-Length": "4",
            },
        },
        {
            status: 206,
            headers: {
                ETag: '"wrong-etag"',
                "Content-Range": `bytes 0-3/${MECH_157_SIZE}`,
                "Content-Length": "4",
            },
        },
    ];
    for (const spec of badSpecs) {
        let pulled = false;
        let cancelled = false;
        nextResponse = () =>
            new Response(
                new ReadableStream(
                    {
                        pull() {
                            pulled = true;
                        },
                        cancel() {
                            cancelled = true;
                        },
                    },
                    { highWaterMark: 0 },
                ),
                spec,
            );
        const rejected = await call157();
        assert.equal(rejected.status, 503);
        assert.equal(rejected.headers.get("Cache-Control"), "no-store");
        assert.equal(pulled, false);
        assert.equal(cancelled, true);
    }
});
