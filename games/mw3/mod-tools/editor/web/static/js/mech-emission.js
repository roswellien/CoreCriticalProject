"use strict";

const element = (id) => document.getElementById(id);
const viewport = element("viewport");
const textureCanvas = element("texture");
const uvFields = ["u-min", "v-min", "u-max", "v-max"].map(element);
const positionFields = ["anchor-x", "anchor-y", "anchor-z"].map(element);
const lods = [{}, {}];
const scene = new THREE.Scene();
const camera = new THREE.PerspectiveCamera(40, 1, 0.01, 1000);
const spill = new THREE.Group();
const ray = new THREE.Raycaster();
const center = new THREE.Vector3();
let renderer;
let controls;
let radius = 1;
let lod = 0;
let batch = 0;
let begin;
let placing = false;
let exporting = false;

const current = () => lods[lod];
const activeBatch = () => current().model?.batches[batch];
const record = () => current().records?.find((item) => item.batch === batch);

function status(message) {
    element("status").textContent = message;
}

function previews(model) {
    for (const entry of model.batches) {
        const material = entry.mesh.material;
        entry.uniforms = {
            glowStrength: { value: 0 },
            glowRegions: { value: Array.from({ length: 32 }, () => new THREE.Vector4()) },
            glowCount: { value: 0 },
        };
        material.onBeforeCompile = (shader) => {
            Object.assign(shader.uniforms, entry.uniforms);
            shader.fragmentShader = shader.fragmentShader
                .replace(
                    "#include <common>",
                    "#include <common>\nuniform float glowStrength;\nuniform vec4 glowRegions[32];\nuniform int glowCount;",
                )
                .replace(
                    "#include <emissivemap_fragment>",
                    "#include <emissivemap_fragment>\n" +
                        "for (int i = 0; i < 32; ++i) {" +
                        "if (i >= glowCount) break; vec4 r = glowRegions[i];" +
                        "if (all(greaterThanEqual(vUv, r.xy)) && all(lessThanEqual(vUv, r.zw))) {" +
                        "totalEmissiveRadiance += diffuseColor.rgb * glowStrength; break; }}",
                );
        };
    }
}

function applyEffects() {
    const state = current();
    if (!state.model) return;
    spill.clear();
    const showGlow = element("glow").checked;
    const showSpill = element("spill").checked;
    for (const [index, entry] of state.model.batches.entries()) {
        const glow = state.records.find((item) => item.batch === index);
        entry.uniforms.glowStrength.value = showGlow && glow ? glow.strength : 0;
        entry.uniforms.glowCount.value = showGlow && glow ? glow.regions.length : 0;
        glow?.regions.forEach((region, offset) =>
            entry.uniforms.glowRegions.value[offset].fromArray(region),
        );
        // Preview the selected batch's spill to keep the interactive light count bounded.
        if (index !== batch || !showSpill || !glow?.regions.length || !glow.strength) continue;
        for (const anchor of glow.anchors) {
            if (!anchor.radius || !anchor.intensity) continue;
            const light = new THREE.PointLight(
                new THREE.Color().fromArray(anchor.color),
                anchor.intensity * 12,
                anchor.radius,
                2,
            );
            light.position.copy(
                entry.mesh.localToWorld(new THREE.Vector3().fromArray(anchor.position)),
            );
            spill.add(light);
        }
    }
}

function paintTexture(drag) {
    const canvas = textureCanvas;
    const context = canvas.getContext("2d");
    context.clearRect(0, 0, canvas.width, canvas.height);
    const entry = activeBatch();
    if (!entry) return;
    if (!entry.thumbnail) {
        const { data, width, height } = entry.mesh.material.map.image;
        const preview = document.createElement("canvas");
        preview.width = Math.min(512, width);
        preview.height = Math.min(512, height);
        const painter = preview.getContext("2d");
        const image = painter.createImageData(preview.width, preview.height);
        for (let y = 0; y < preview.height; y++) {
            const row = Math.floor((y * height) / preview.height);
            for (let x = 0; x < preview.width; x++) {
                const source = (row * width + Math.floor((x * width) / preview.width)) * 4;
                const target = (y * preview.width + x) * 4;
                image.data[target] = data[source];
                image.data[target + 1] = data[source + 1];
                image.data[target + 2] = data[source + 2];
                image.data[target + 3] = 255;
            }
        }
        painter.putImageData(image, 0, 0);
        entry.thumbnail = preview;
    }
    context.drawImage(entry.thumbnail, 0, 0, canvas.width, canvas.height);
    function rectangle(region, color) {
        const [left, top, right, bottom] = region;
        context.strokeStyle = color;
        context.lineWidth = 1.5;
        context.strokeRect(
            left * canvas.width,
            top * canvas.height,
            (right - left) * canvas.width,
            (bottom - top) * canvas.height,
        );
    }
    record()?.regions.forEach((region, index) => {
        rectangle(region, index === element("region").selectedIndex ? "#ffdd68" : "#75e1ff");
    });
    if (drag) rectangle(drag, "#ffffff");
}

function selectOptions(control, items, selection) {
    control.replaceChildren(...items.map((label) => new Option(label)));
    control.selectedIndex = items.length ? Math.min(Math.max(selection, 0), items.length - 1) : -1;
}

function refresh(
    regionSelection = element("region").selectedIndex,
    anchorSelection = element("anchor").selectedIndex,
) {
    const entry = activeBatch();
    const glow = record();
    const regionField = element("region");
    const anchorField = element("anchor");
    element("material-settings").disabled = !entry?.rigid || current().busy;
    element("spill-settings").disabled = !entry?.rigid || current().busy;
    element("emission-file").disabled = !entry || current().busy;
    element("strength").value = glow?.strength ?? 0.35;
    selectOptions(
        regionField,
        (glow?.regions ?? []).map((_, index) => "Region " + (index + 1)),
        regionSelection,
    );
    selectOptions(
        anchorField,
        (glow?.anchors ?? []).map((item) => item.id),
        anchorSelection,
    );
    const region = glow?.regions[regionField.selectedIndex];
    const anchor = glow?.anchors[anchorField.selectedIndex];
    uvFields.forEach((input, index) => (input.value = region?.[index] ?? ""));
    positionFields.forEach((input, index) => (input.value = anchor?.position[index] ?? ""));
    element("light-color").value = anchor
        ? "#" + new THREE.Color().fromArray(anchor.color).convertLinearToSRGB().getHexString()
        : "#ff2600";
    element("light-radius").value = anchor?.radius ?? 1.2;
    element("light-intensity").value = anchor?.intensity ?? 0.1;
    element("remove-region").disabled = !region;
    element("remove-anchor").disabled = !anchor;
    element("apply-anchor").disabled = !anchor;
    element("export").disabled =
        exporting ||
        lods.some((state) => state.busy || !state.records?.some((item) => item.regions.length));
    paintTexture();
    applyEffects();
}

function editable() {
    let glow = record();
    if (!glow) {
        if (current().records.length >= 64)
            throw new Error("A model can have at most 64 glowing batches.");
        let id = "batch-" + batch;
        while (current().records.some((item) => item.id === id)) id += "_";
        glow = { id, batch, strength: 0.35, regions: [], anchors: [] };
        current().records.push(glow);
    }
    return glow;
}

function perform(action) {
    try {
        action();
    } catch (error) {
        status(error.message);
    }
}

function frameModel(front) {
    if (!current().model || !controls) return;
    const direction = new THREE.Vector3(1, front ? 0 : -0.5, front ? 0 : 0.22).normalize();
    camera.position
        .copy(center)
        .addScaledVector(direction, (radius * 3.6) / Math.min(1, camera.aspect));
    camera.near = radius * 0.001;
    camera.far = radius * 300;
    camera.updateProjectionMatrix();
    controls.target.copy(center);
    controls.maxDistance = radius * 30;
    controls.update();
}

function showModel() {
    placing = false;
    viewport.classList.remove("placing");
    for (const state of lods) {
        if (state.model) scene.remove(state.model.root);
    }
    spill.clear();
    const model = current().model;
    const group = element("batch");
    group.replaceChildren();
    if (model) {
        scene.add(model.root);
        model.root.updateMatrixWorld(true);
        const sphere = new THREE.Box3()
            .setFromObject(model.root)
            .getBoundingSphere(new THREE.Sphere());
        center.copy(sphere.center);
        radius = Math.max(sphere.radius, 0.1);
        model.batches.forEach((entry, index) => {
            const option = new Option(index + " · " + entry.owner + " / " + entry.material, index);
            option.disabled = !entry.rigid;
            group.add(option);
        });
        const first = current().records[0]?.batch ?? model.batches.findIndex((item) => item.rigid);
        group.value = String(first);
        batch = first;
        frameModel(false);
    }
    refresh();
}

function disposeModel(model) {
    if (!model) return;
    scene.remove(model.root);
    const textures = new Set();
    for (const { mesh } of model.batches) {
        mesh.geometry.dispose();
        textures.add(mesh.material.map);
        mesh.material.dispose();
    }
    textures.forEach((texture) => texture.dispose());
}

async function chooseAsset(id, field, limit) {
    const input = element(id);
    const file = input.files[0];
    input.value = "";
    if (!file) return;
    const state = current();
    if (file.size > limit || !file.size) {
        status("That file exceeds the supported size or is empty.");
        return;
    }
    if (
        state.model &&
        state.records.length &&
        !window.confirm("Replace files and clear emission edits for this LOD?")
    )
        return;
    state[field] = file;
    if (!state.mesh || !state.textures) {
        status("Choose the matching mesh and color texture.");
        return;
    }
    const request = Symbol();
    state.request = request;
    state.busy = true;
    placing = false;
    viewport.classList.remove("placing");
    refresh();
    try {
        const [mesh, textures] = await Promise.all([
            state.mesh.arrayBuffer(),
            state.textures.arrayBuffer(),
        ]);
        if (state.request !== request) return;
        const model = readEmissionModel(mesh, textures);
        previews(model);
        disposeModel(state.model);
        Object.assign(state, { model, records: [], inputs: [state.mesh, state.textures] });
        status("Loaded " + state.inputs.map((item) => item.name).join(" and ") + ".");
    } catch (error) {
        status(error.message);
    } finally {
        if (state.request === request) {
            state.busy = false;
            if (state === current()) showModel();
            else refresh();
        }
    }
}

function frame(parts) {
    return parts.flatMap((part) => {
        const length = new DataView(new ArrayBuffer(4));
        length.setUint32(0, part.size, true);
        return [length.buffer, part];
    });
}

async function request(kind, parts) {
    const response = await fetch("/api/emission/" + kind, {
        method: "POST",
        body: new Blob(parts, { type: "application/octet-stream" }),
    });
    if (!response.ok) {
        const error = await response.json().catch(() => null);
        throw new Error(
            error?.message ?? "The Studio server could not process the emission files.",
        );
    }
    return response;
}

element("mesh-file").addEventListener("change", () =>
    chooseAsset("mesh-file", "mesh", 64 * 1024 ** 2),
);
element("texture-file").addEventListener("change", () =>
    chooseAsset("texture-file", "textures", 128 * 1024 ** 2),
);
element("emission-file").addEventListener("change", async (event) => {
    const file = event.target.files[0];
    event.target.value = "";
    if (!file) return;
    const state = current();
    if (state.records.length && !window.confirm("Replace the emission edits for this LOD?")) return;
    const inputs = state.inputs;
    state.busy = true;
    refresh();
    try {
        if (file.size > 1024 ** 2 || !file.size)
            throw new Error("Choose an emission file up to 1 MiB.");
        const response = await request("import", frame([...inputs, file]));
        const { records } = await response.json();
        if (state.inputs !== inputs) return;
        state.records = records;
        if (state === current()) showModel();
        status("Imported " + file.name + ".");
    } catch (error) {
        status(error.message);
    } finally {
        if (state.inputs === inputs) state.busy = false;
        refresh();
    }
});
element("export").addEventListener("click", async () => {
    exporting = true;
    refresh();
    status("Validating both LODs against their source assets…");
    try {
        const body = lods.flatMap((state) => {
            const records = state.records.filter((item) => item.regions.length);
            return frame([...state.inputs, new Blob([JSON.stringify(records)])]);
        });
        const response = await request("export", body);
        const url = URL.createObjectURL(await response.blob());
        const link = document.createElement("a");
        link.href = url;
        link.download = "mech-emission.zip";
        link.click();
        setTimeout(() => URL.revokeObjectURL(url), 1000);
        status("Exported close and distance emission files and their pack manifest entries.");
    } catch (error) {
        status(error.message);
    } finally {
        exporting = false;
        refresh();
    }
});
element("lod").addEventListener("change", () => {
    lod = Number(element("lod").value);
    showModel();
    const inputs = current().inputs;
    status(
        inputs
            ? inputs.map((item) => item.name).join(" and ")
            : "Open the mesh and color texture for this LOD.",
    );
});
element("batch").addEventListener("change", () => {
    batch = Number(element("batch").value);
    placing = false;
    viewport.classList.remove("placing");
    refresh(0, 0);
});
element("region").addEventListener("change", () => refresh());
element("anchor").addEventListener("change", () => refresh());
for (const id of ["glow", "spill"]) element(id).addEventListener("change", applyEffects);
element("front").addEventListener("click", () => frameModel(true));
element("orbit").addEventListener("click", () => frameModel(false));
element("strength").addEventListener("change", () =>
    perform(() => {
        const value = element("strength").valueAsNumber;
        if (!(value >= 0 && value <= 2)) throw new Error("Brightness must be from 0 to 2.");
        editable().strength = value;
        refresh();
    }),
);

function uvAt(event) {
    const box = textureCanvas.getBoundingClientRect();
    return [
        THREE.MathUtils.clamp((event.clientX - box.left) / box.width, 0, 1),
        THREE.MathUtils.clamp((event.clientY - box.top) / box.height, 0, 1),
    ];
}

function rectFrom(first, last) {
    return [
        Math.min(first[0], last[0]),
        Math.min(first[1], last[1]),
        Math.max(first[0], last[0]),
        Math.max(first[1], last[1]),
    ];
}

function setRegion(region, index) {
    const [left, top, right, bottom] = region;
    if (!(left >= 0 && left < right && right <= 1 && top >= 0 && top < bottom && bottom <= 1)) {
        throw new Error("Enter a rectangle with ordered UV bounds between 0 and 1.");
    }
    const glow = editable();
    if (index === -1 && glow.regions.length >= 32)
        throw new Error("This batch already has 32 glow regions.");
    const target = index < 0 ? glow.regions.length : index;
    glow.regions[target] = region;
    refresh(target);
}

textureCanvas.addEventListener("pointerdown", (event) => {
    if (!activeBatch()?.rigid || event.button !== 0) return;
    begin = uvAt(event);
    textureCanvas.setPointerCapture(event.pointerId);
});
textureCanvas.addEventListener("pointermove", (event) => {
    if (begin) paintTexture(rectFrom(begin, uvAt(event)));
});
textureCanvas.addEventListener("pointerup", (event) => {
    if (!begin) return;
    const region = rectFrom(begin, uvAt(event));
    begin = null;
    perform(() => setRegion(region, -1));
});
textureCanvas.addEventListener("pointercancel", () => {
    begin = null;
    paintTexture();
});
element("apply-region").addEventListener("click", () =>
    perform(() => {
        setRegion(
            uvFields.map((input) => input.valueAsNumber),
            element("region").selectedIndex,
        );
    }),
);
element("remove-region").addEventListener("click", () => {
    record()?.regions.splice(element("region").selectedIndex, 1);
    refresh();
});
element("place-anchor").addEventListener("click", () => {
    placing = true;
    viewport.classList.add("placing");
    status("Click the selected mesh batch to place a spill light. Press Esc to cancel.");
});
window.addEventListener("keydown", (event) => {
    if (event.key === "Escape" && placing) {
        placing = false;
        viewport.classList.remove("placing");
        status("Placement canceled.");
    }
});
element("remove-anchor").addEventListener("click", () => {
    record()?.anchors.splice(element("anchor").selectedIndex, 1);
    refresh();
});
element("apply-anchor").addEventListener("click", () =>
    perform(() => {
        const anchor = record()?.anchors[element("anchor").selectedIndex];
        if (!anchor) return;
        const position = positionFields.map((input) => input.valueAsNumber);
        const color = new THREE.Color(element("light-color").value).convertSRGBToLinear().toArray();
        const radius = element("light-radius").valueAsNumber;
        const intensity = element("light-intensity").valueAsNumber;
        if (
            !position.every(Number.isFinite) ||
            !(radius >= 0 && radius <= 4 && intensity >= 0 && intensity <= 2)
        ) {
            throw new Error(
                "Enter finite coordinates, a radius from 0 to 4, and intensity from 0 to 2.",
            );
        }
        const geometry = activeBatch().mesh.geometry;
        if (!geometry.boundingBox) geometry.computeBoundingBox();
        const allowed = geometry.boundingBox.clone().expandByScalar(4);
        if (!allowed.containsPoint(new THREE.Vector3().fromArray(position))) {
            throw new Error("Keep the light within four units of the selected batch.");
        }
        Object.assign(anchor, { position, color, radius, intensity });
        refresh();
    }),
);

function initialize() {
    camera.up.set(0, 0, 1);
    renderer = new THREE.WebGLRenderer({ antialias: true });
    renderer.outputEncoding = THREE.sRGBEncoding;
    scene.background = new THREE.Color(0x111217);
    scene.add(new THREE.HemisphereLight(0x9babc0, 0x55516c, 0.55), spill);
    viewport.append(renderer.domElement);
    controls = new THREE.OrbitControls(camera, renderer.domElement);
    new ResizeObserver(() => {
        renderer.setSize(viewport.clientWidth, viewport.clientHeight);
        camera.aspect = viewport.clientWidth / Math.max(1, viewport.clientHeight);
        camera.updateProjectionMatrix();
    }).observe(viewport);
    let pointerDown;
    renderer.domElement.addEventListener("pointerdown", (event) => {
        pointerDown = [event.clientX, event.clientY];
    });
    renderer.domElement.addEventListener("pointerup", (event) =>
        perform(() => {
            const entry = activeBatch();
            if (
                !placing ||
                !entry?.rigid ||
                event.button !== 0 ||
                !pointerDown ||
                Math.hypot(event.clientX - pointerDown[0], event.clientY - pointerDown[1]) > 5
            )
                return;
            const box = renderer.domElement.getBoundingClientRect();
            ray.setFromCamera(
                new THREE.Vector2(
                    (2 * (event.clientX - box.left)) / box.width - 1,
                    1 - (2 * (event.clientY - box.top)) / box.height,
                ),
                camera,
            );
            const hit = ray.intersectObject(current().model.root, true)[0];
            if (hit?.object !== entry.mesh)
                throw new Error("Click a visible surface on the selected batch.");
            const glow = editable();
            if (glow.anchors.length >= 8)
                throw new Error("This batch already has eight spill lights.");
            let index = 1;
            while (glow.anchors.some((item) => item.id === "light-" + index)) index++;
            const position = entry.mesh.worldToLocal(hit.point).toArray();
            const color = new THREE.Color("#ff2600").convertSRGBToLinear().toArray();
            glow.anchors.push({
                id: "light-" + index,
                position,
                color,
                radius: 1.2,
                intensity: 0.1,
            });
            placing = false;
            viewport.classList.remove("placing");
            status("Placed a spill light on the selected batch.");
            refresh(undefined, glow.anchors.length - 1);
        }),
    );
    renderer.setAnimationLoop(() => renderer.render(scene, camera));
}

perform(initialize);
