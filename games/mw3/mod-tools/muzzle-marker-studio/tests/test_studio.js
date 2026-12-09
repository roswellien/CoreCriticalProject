"use strict";

const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const test = require("node:test");
const vm = require("node:vm");
const source = fs.readFileSync(path.join(__dirname, "../studio.js"), "utf8");

function context(scene = {}, loaderFailure = null) {
    const messages = [];
    const sandbox = {
        TextDecoder,
        DataView,
        Uint8Array,
        ArrayBuffer,
        THREE: {
            LoadingManager: class {
                setURLModifier() {}
            },
            GLTFLoader: class {
                parse(buffer, base, resolve, reject) {
                    if (loaderFailure === "throw") throw new TypeError("Cannot read asset");
                    if (loaderFailure === "reject") {
                        reject(new TypeError("Cannot read accessor"));
                        return;
                    }
                    resolve({ scene });
                }
            },
        },
        renderer: {},
        markers: [],
        modelRequest: 0,
        status: (message) => messages.push(message),
        disposeMesh: () => {},
    };
    vm.createContext(sandbox);
    // Exercise the production import functions without starting a WebGL render loop.
    vm.runInContext(
        source.slice(source.indexOf("function readGlb("), source.indexOf("function meshPath(")),
        sandbox,
    );
    return { sandbox, messages };
}

function realContext() {
    const result = context();
    for (const filename of ["../../editor/web/static/js/three.min.js", "../vendor/GLTFLoader.js"]) {
        vm.runInContext(fs.readFileSync(path.join(__dirname, filename), "utf8"), result.sandbox);
    }
    return result;
}

function glb(document, binary = null) {
    const text = typeof document === "string" ? document : JSON.stringify(document);
    const json = Buffer.from(text.padEnd(Math.ceil(Buffer.byteLength(text) / 4) * 4, " "));
    const buffer = new ArrayBuffer(20 + json.length + (binary ? 8 + binary.byteLength : 0));
    const view = new DataView(buffer);
    [0x46546c67, 2, buffer.byteLength, json.length, 0x4e4f534a].forEach((value, i) =>
        view.setUint32(i * 4, value, true),
    );
    new Uint8Array(buffer, 20).set(json);
    if (binary) {
        view.setUint32(20 + json.length, binary.byteLength, true);
        view.setUint32(24 + json.length, 0x004e4942, true);
        new Uint8Array(buffer, 28 + json.length).set(new Uint8Array(binary));
    }
    return buffer;
}

for (const [name, document] of [
    ["invalid JSON", "{"],
    ["null JSON", "null"],
    ["array JSON", "[]"],
    ["buffers object", { buffers: {} }],
    ["images string", { images: "bad" }],
    ["null buffer", { buffers: [null] }],
    ["primitive image", { images: [1] }],
    ["array buffer entry", { buffers: [[]] }],
]) {
    test("GLB UI error: " + name, async () => {
        const { sandbox, messages } = context();
        await sandbox.openModel({
            name: "bad.glb",
            size: 100,
            arrayBuffer: async () => glb(document),
        });
        assert.match(messages.at(-1), /Could not open the model.*GLB.*JSON/);
        assert.doesNotMatch(messages.at(-1), /TypeError|Cannot|iterable|Unexpected|operator/);
    });
}

test("GLB missing scene gives UI error", async () => {
    const { sandbox, messages } = realContext();
    await sandbox.openModel({
        name: "empty.glb",
        size: 100,
        arrayBuffer: async () => glb({ asset: { version: "2.0" }, scenes: [] }),
    });
    assert.match(messages.at(-1), /Could not open the model.*GLB.*scene/);
});

test("GLB embedded resources still load and external resources fail", async () => {
    const { sandbox } = realContext();
    const triangle = new Float32Array([0, 0, 0, 1, 0, 0, 0, 1, 0]);
    const document = {
        asset: { version: "2.0" },
        scene: 0,
        scenes: [{ nodes: [0] }],
        nodes: [{ mesh: 0 }],
        meshes: [{ primitives: [{ attributes: { POSITION: 0 } }] }],
        buffers: [{ byteLength: 36 }],
        bufferViews: [{ buffer: 0, byteLength: 36 }],
        accessors: [
            {
                bufferView: 0,
                componentType: 5126,
                count: 3,
                type: "VEC3",
                min: [0, 0, 0],
                max: [1, 1, 0],
            },
        ],
    };
    const root = await sandbox.readGlb(glb(document, triangle.buffer));
    assert.equal(root.isObject3D, true);
    let positions;
    root.traverse((object) => {
        if (object.isMesh) positions = object.geometry.attributes.position;
    });
    assert.deepEqual(Array.from(positions.array), Array.from(triangle));
    await assert.rejects(
        async () => sandbox.readGlb(glb({ images: [{ uri: "x.png" }] })),
        /self-contained GLB/,
    );
});

for (const extension of ["glb", "stl", "bwmesh"]) {
    test("oversize " + extension + " rejected before read", async () => {
        const { sandbox, messages } = context();
        let read = false;
        await sandbox.openModel({
            name: "large." + extension,
            size: 64 * 1024 * 1024 + 1,
            arrayBuffer: async () => {
                read = true;
                throw new Error("read happened");
            },
        });
        assert.equal(read, false);
        assert.match(messages.at(-1), /64 MiB/);
    });
}

test("node names share strip and lowercase normalization", () => {
    const sandbox = vm.createContext({});
    vm.runInContext(fs.readFileSync(path.join(__dirname, "../draft.js"), "utf8"), sandbox);
    assert.equal(sandbox.normalizeNodeName(" TorSO "), "torso");
    assert.throws(() => sandbox.normalizeNodeName(null), /name.*text/);
    const draft = sandbox.validateDraft(
        {
            schema: "mw3-muzzle-authoring-v1",
            model: { sha256: "test" },
            axis: { up: "+Y", forward: "+Z", units: 1 },
            markers: [
                { id: "1", label: "test", node: null, xyz: [1, 2, 3], firepoint: " FIREPOINT01 " },
            ],
        },
        { sha256: "test" },
    );
    assert.equal(draft.markers[0].firepoint, "firepoint01");
});

for (const failure of ["throw", "reject"]) {
    test("GLB loader failure gives UI error: " + failure, async () => {
        const { sandbox, messages } = context({}, failure);
        await sandbox.openModel({ name: "bad.glb", size: 100, arrayBuffer: async () => glb({}) });
        assert.match(messages.at(-1), /Could not open the model.*GLB.*invalid model data/);
        assert.doesNotMatch(messages.at(-1), /Cannot|TypeError/);
    });
}

test("model size limit includes the boundary", async () => {
    const { sandbox, messages } = context();
    let read = false;
    await sandbox.openModel({
        name: "boundary.glb",
        size: 64 * 1024 * 1024,
        arrayBuffer: async () => {
            read = true;
            throw new Error("test read reached");
        },
    });
    assert.equal(read, true);
    assert.match(messages.at(-1), /test read reached/);
});

const headlightDraftContext = vm.createContext({});
vm.runInContext(
    fs.readFileSync(path.join(__dirname, "../draft.js"), "utf8"),
    headlightDraftContext,
);
const sourceModel = { name: "chassis.bwmesh", sha256: "fixture" };
const sourceAxis = { up: "-Z", forward: "+X", units: 1 };
const firepoint = {
    id: "muzzle",
    label: "Laser",
    node: "head",
    xyz: [1, 2, 3],
    firepoint: "firepoint05",
};
const headlight = { id: "lamp", label: "Lamp", node: "head", xyz: [4, 5, 6], direction: [0, 3, 4] };

function validateMarkers(markers) {
    return headlightDraftContext.validateDraft(
        { schema: "mw3-muzzle-authoring-v1", model: sourceModel, axis: sourceAxis, markers },
        sourceModel,
    );
}

test("headlight export isolates placed lamps and preserves saved firepoint positions", () => {
    const draft = validateMarkers([firepoint, headlight]);
    assert.deepEqual(JSON.parse(JSON.stringify(draft.markers[0])), firepoint);
    const exported = JSON.parse(JSON.stringify(headlightDraftContext.headlightExport(draft)));
    assert.deepEqual(exported, {
        schema: "mw3-headlight-placement-v1",
        model: sourceModel,
        axis: sourceAxis,
        mounts: [{ ...headlight, direction: [0, 0.6, 0.8] }],
    });
    assert.deepEqual(headlight.direction, [0, 3, 4]);
});

test("headlight draft rejects invalid directions, firepoint bindings, and excess lamps", () => {
    for (const direction of [null, [0, 0, 0], [1, 2], [Infinity, 0, 0], ["1", 0, 0]]) {
        assert.equal(validateMarkers([{ ...headlight, direction }]), null);
    }
    assert.equal(validateMarkers([{ ...headlight, firepoint: "firepoint05" }]), null);
    const lamps = Array.from({ length: 8 }, (_, index) => ({ ...headlight, id: String(index) }));
    assert.equal(validateMarkers(lamps).markers.length, 8);
    assert.equal(validateMarkers([...lamps, headlight]), null);
});
