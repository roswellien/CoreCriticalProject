"use strict";

const get = (id) => document.getElementById(id);
const viewport = get("viewport");
const pinLayer = get("pins");
const coordinates = ["x", "y", "z"].map(get);
const aimCoordinates = ["aim-x", "aim-y", "aim-z"].map(get);
const scene = new THREE.Scene();
const camera = new THREE.PerspectiveCamera(43, 1, 0.01, 1000);
const ray = new THREE.Raycaster();
const center = new THREE.Vector3();
const headings = {
    "+X": [1, 0, 0],
    "-X": [-1, 0, 0],
    "+Y": [0, 1, 0],
    "-Y": [0, -1, 0],
    "+Z": [0, 0, 1],
    "-Z": [0, 0, -1],
};
const ambient = new THREE.HemisphereLight(0xffffff, 0x928fb0, 1.6);
const key = new THREE.DirectionalLight(0xffffff, 2);
key.position.set(3, 6, 4);
const aimArrow = new THREE.ArrowHelper(
    new THREE.Vector3(1, 0, 0),
    new THREE.Vector3(),
    1,
    0xffcf59,
);
aimArrow.visible = false;
scene.add(ambient, key, aimArrow);

let renderer;
let controls;
let modelRoot;
let model;
let modelFormat;
let markers = [];
let selected;
let mode;
let radius = 1;
let modelRequest = 0;
let draftRequest = 0;
let pressing;
let pins = [];

function status(message) {
    get("status").textContent = message;
}

function axis() {
    return {
        up: get("up").value,
        forward: get("forward").value,
        units: get("units").valueAsNumber,
    };
}

function setAxis(value) {
    get("up").value = value.up;
    get("forward").value = value.forward;
    get("units").value = value.units;
}

function showView(view) {
    if (!modelRoot) return;
    const { up, forward } = axis();
    const upVector = new THREE.Vector3(...headings[up]);
    const frontVector = new THREE.Vector3(...headings[forward]);
    const rightVector = new THREE.Vector3().crossVectors(upVector, frontVector);
    const direction = {
        front: frontVector.clone(),
        left: rightVector.clone().negate(),
        right: rightVector.clone(),
        orbit: frontVector.addScaledVector(rightVector, 0.65).addScaledVector(upVector, 0.45),
    }[view].normalize();
    controls?.dispose();
    camera.up.copy(upVector);
    camera.position
        .copy(center)
        .addScaledVector(direction, radius * (3.5 / Math.min(1, camera.aspect)));
    camera.near = radius * 0.001;
    camera.far = radius * Math.max(100, 8 / camera.aspect);
    camera.updateProjectionMatrix();
    controls = new THREE.OrbitControls(camera, renderer.domElement);
    controls.target.copy(center);
    controls.minDistance = radius * 0.04;
    controls.maxDistance = camera.far * 0.8;
    controls.update();
}

function refresh() {
    const enabled = Boolean(model);
    for (const id of ["up", "forward", "units", "markers", "save", "draft-file"])
        get(id).disabled = !enabled;
    get("add").disabled = !enabled || markers.length >= markerLimit;
    const headlight = Boolean(selected?.direction);
    const lampCount = markers.filter((marker) => marker.direction).length;
    get("add-headlight").disabled = get("add").disabled || lampCount >= headlightLimit;
    get("export-headlights").disabled = !enabled || lampCount === 0;
    get("headlight-fields").hidden = !headlight;
    get("firepoint-field").hidden = headlight;
    get("firepoint").disabled = !selected || headlight || modelFormat !== "bwmesh";
    aimCoordinates.forEach((input, index) => {
        input.value = selected?.direction?.[index] ?? "";
    });
    aimArrow.visible = headlight;
    if (headlight) {
        aimArrow.position.fromArray(selected.xyz);
        aimArrow.setDirection(new THREE.Vector3().fromArray(selected.direction));
        aimArrow.setLength(radius * 0.5);
    }
    get("export-mw3").disabled =
        modelFormat !== "bwmesh" || !markers.some((marker) => marker.firepoint);
    for (const id of ["move", "remove", "label", "node", "x", "y", "z"])
        get(id).disabled = !selected;
    for (const button of document.querySelectorAll("[data-view]")) button.disabled = !enabled;
    get("markers").replaceChildren(
        ...markers.map((marker, index) => {
            const option = new Option(index + 1 + ". " + (marker.label || "Unnamed"), marker.id);
            option.selected = selected === marker;
            return option;
        }),
    );
    get("label").value = selected?.label ?? "";
    get("firepoint").value = selected?.firepoint ?? "";
    get("node").value = selected?.node ?? "";
    coordinates.forEach((input, i) => {
        input.value = selected?.xyz[i] ?? "";
    });
    pins = markers.map((marker, index) => {
        const pin = document.createElement("button");
        pin.className = "pin";
        if (marker.direction) pin.classList.add("headlight-pin");
        pin.textContent = index + 1;
        pin.setAttribute("aria-label", marker.label || "Marker " + (index + 1));
        pin.setAttribute("aria-pressed", String(marker === selected));
        pin.addEventListener("click", () => select(marker));
        return pin;
    });
    pinLayer.replaceChildren(...pins);
}

function select(marker) {
    selected = marker;
    setMode(null);
    refresh();
}

function setMode(value) {
    mode = value;
    viewport.classList.toggle("placing", Boolean(value));
}

function disposeMesh(root) {
    if (!root) return;
    const disposed = new Set();
    const release = (value) => {
        if (value && !disposed.has(value)) {
            disposed.add(value);
            value.dispose();
        }
    };
    root.traverse((object) => {
        release(object.geometry);
        if (!object.material) return;
        for (const material of [].concat(object.material)) {
            for (const value of Object.values(material)) {
                if (value?.isTexture) {
                    release(value);
                    const source = value.image;
                    if (source && typeof source.close === "function" && !disposed.has(source)) {
                        disposed.add(source);
                        source.close();
                    }
                }
            }
            release(material);
        }
    });
}

function readGlb(buffer) {
    if (buffer.byteLength < 20) throw new Error("Incomplete GLB file.");
    const view = new DataView(buffer);
    const jsonLength = view.getUint32(12, true);
    if (
        view.getUint32(0, true) !== 0x46546c67 ||
        view.getUint32(4, true) !== 2 ||
        view.getUint32(8, true) !== buffer.byteLength ||
        view.getUint32(16, true) !== 0x4e4f534a ||
        jsonLength > buffer.byteLength - 20
    ) {
        throw new Error("Choose a valid GLB 2.0 file.");
    }
    let gltf;
    try {
        gltf = JSON.parse(new TextDecoder().decode(new Uint8Array(buffer, 20, jsonLength)));
    } catch {
        throw new Error("The GLB contains invalid JSON.");
    }
    if (!gltf || typeof gltf !== "object" || Array.isArray(gltf)) {
        throw new Error("The GLB JSON must contain a model object.");
    }
    for (const field of ["buffers", "images"]) {
        const entries = gltf[field] === undefined ? [] : gltf[field];
        if (
            !Array.isArray(entries) ||
            entries.some((entry) => !entry || typeof entry !== "object" || Array.isArray(entry))
        ) {
            throw new Error("The GLB has invalid JSON entries in " + field + ".");
        }
        if (entries.some((entry) => "uri" in entry)) {
            throw new Error("Export a self-contained GLB with embedded textures and buffers.");
        }
    }
    const manager = new THREE.LoadingManager();
    manager.setURLModifier((url) => {
        if (url.startsWith("blob:") || url.startsWith("data:")) return url;
        throw new Error("The GLB tried to load an external resource.");
    });
    return new Promise((resolve, reject) => {
        const invalidModel = () => reject(new Error("The GLB contains invalid model data."));
        try {
            new THREE.GLTFLoader(manager).parse(
                buffer,
                "",
                (result) => {
                    if (!result?.scene) {
                        reject(new Error("The GLB has no default scene to display."));
                        return;
                    }
                    resolve(result.scene);
                },
                invalidModel,
            );
        } catch {
            invalidModel();
        }
    });
}

function readStl(buffer) {
    const geometry = new THREE.STLLoader().parse(buffer);
    if (!geometry.attributes.position?.count) {
        geometry.dispose();
        throw new Error("The STL contains no triangles.");
    }
    return new THREE.Mesh(
        geometry,
        new THREE.MeshStandardMaterial({ color: 0xa7a4ba, side: THREE.DoubleSide }),
    );
}

async function openModel(file) {
    if (!file || !renderer) return;
    if (
        markers.length &&
        !confirm("Replace this model and its current markers? Save markers first to keep a copy.")
    )
        return;
    const request = ++modelRequest;
    const suffix = file.name.split(".").pop().toLowerCase();
    const extension = suffix === "bin" ? "bwmesh" : suffix;
    let candidate;
    status("Opening " + file.name + "…");
    try {
        // 64 MiB leaves room above the local Hatamoto BWMESH (3.8 MB) and
        // decoded mechlib JSON (largest local sample: 223 KB), while bounding
        // the initial GLB/STL/BWMESH copy and leaving room for larger exports.
        // The reference converter worktree had no Hatamoto GLB to measure.
        if (file.size > 64 * 1024 * 1024) {
            throw new Error("Model file exceeds 64 MiB. Export a smaller model.");
        }
        const bytes = await file.arrayBuffer();
        switch (extension) {
            case "stl":
                candidate = readStl(bytes);
                break;
            case "glb":
                candidate = await readGlb(bytes);
                break;
            case "bwmesh":
                candidate = readPreparedMesh(bytes);
                break;
            default:
                throw new Error("Choose a GLB, STL, or prepared BWMESH4 file.");
        }
        candidate.updateMatrixWorld(true);
        const bounds = new THREE.Box3().setFromObject(candidate);
        const sphere = bounds.getBoundingSphere(new THREE.Sphere());
        if (
            bounds.isEmpty() ||
            !Number.isFinite(sphere.radius) ||
            !sphere.center.toArray().every(Number.isFinite) ||
            sphere.radius <= 0
        ) {
            throw new Error("The model needs visible geometry with finite, nonzero dimensions.");
        }
        const digest = await crypto.subtle.digest("SHA-256", bytes);
        if (request !== modelRequest) return;
        if (modelRoot) scene.remove(modelRoot);
        disposeMesh(modelRoot);
        modelRoot = candidate;
        candidate = null;
        scene.add(modelRoot);
        model = {
            name: file.name,
            sha256: Array.from(new Uint8Array(digest), (byte) =>
                byte.toString(16).padStart(2, "0"),
            ).join(""),
        };
        modelFormat = extension;
        const preparedPreview = extension === "bwmesh";
        ambient.intensity = preparedPreview ? 0.75 : 1.6;
        key.intensity = preparedPreview ? 1.25 : 2;
        if (preparedPreview) key.position.set(5, -4, 7);
        else key.position.set(3, 6, 4);
        center.copy(sphere.center);
        radius = sphere.radius;
        setAxis(
            extension === "glb"
                ? { up: "+Y", forward: "+Z", units: 1 }
                : { up: "+Z", forward: "+X", units: 1 },
        );
        get("model-name").textContent = model.name;
        get("empty").hidden = true;
        markers = [];
        select(null);
        showView("orbit");
        status("Model ready. Select Add marker, then click a surface.");
    } catch (error) {
        if (request === modelRequest)
            status("Could not open the model. " + (error?.message ?? "Invalid model data."));
    } finally {
        disposeMesh(candidate);
    }
}

function meshPath(mesh) {
    const pieces = [];
    for (let object = mesh; object; object = object.parent) {
        const segment = object.name || "<unnamed>";
        const sibling = object === modelRoot ? 0 : object.parent.children.indexOf(object);
        pieces.unshift(segment + "[" + sibling + "]");
        if (object === modelRoot) break;
    }
    const path = pieces.join("/");
    return path.length <= 300 ? path : null;
}

function place(event) {
    if (
        !mode ||
        !pressing ||
        pressing.id !== event.pointerId ||
        event.button !== 0 ||
        Math.hypot(event.clientX - pressing.x, event.clientY - pressing.y) > 5
    )
        return;
    const bounds = renderer.domElement.getBoundingClientRect();
    const cursor = new THREE.Vector2(
        (2 * (event.clientX - bounds.left)) / bounds.width - 1,
        1 - (2 * (event.clientY - bounds.top)) / bounds.height,
    );
    camera.updateMatrixWorld();
    ray.setFromCamera(cursor, camera);
    const hit = ray.intersectObject(modelRoot, true).find((item) => item.object.isMesh);
    if (!hit) {
        status("No surface at that point. Orbit or zoom and try again.");
        return;
    }
    const xyz = hit.point.toArray();
    const node = meshPath(hit.object);
    if (mode === "aim") {
        const direction = normalizeDirection(
            xyz.map((value, index) => value - selected.xyz[index]),
        );
        if (!direction) {
            status("Choose an aim point away from the headlight.");
            return;
        }
        selected.direction = direction;
        select(selected);
        status("Headlight aim updated.");
        return;
    }
    if (mode === "move") {
        Object.assign(selected, { xyz, node });
        select(selected);
    } else {
        const marker = {
            id: crypto.randomUUID(),
            label: (mode === "add-headlight" ? "Headlight " : "Weapon ") + (markers.length + 1),
            ...(mode === "add-headlight" ? { direction: [...headings[axis().forward]] } : {}),
            xyz,
            node,
        };
        markers.push(marker);
        select(marker);
    }
    status("Marker placed. Edit its name or model coordinates in the panel.");
}

async function openDraft(file) {
    if (!file || !model) return;
    if (markers.length && !confirm("Replace the current markers with this saved file?")) return;
    const request = ++draftRequest;
    const current = model;
    try {
        if (file.size > 2_000_000) throw new Error("Marker file exceeds 2 MB.");
        const draft = validateDraft(JSON.parse(await file.text()), current);
        if (current !== model || request !== draftRequest) return;
        if (!draft) throw new Error("Use a saved marker file for this exact model.");
        setAxis(draft.axis);
        markers = draft.markers;
        select(markers[0] ?? null);
        showView("orbit");
        status("Opened " + markers.length + " marker(s).");
    } catch (error) {
        if (current === model && request === draftRequest)
            status("Could not open markers. " + error.message);
    }
}

function saveDraft() {
    const documentData = validateDraft({ schema, model, axis: axis(), markers }, model);
    if (!documentData) {
        status("Enter a positive number for meters per unit before saving.");
        return;
    }
    downloadJson(documentData, ".muzzles.json");
    status("Saved " + markers.length + " marker(s).");
}

function downloadJson(documentData, suffix) {
    const url = URL.createObjectURL(
        new Blob([JSON.stringify(documentData, null, 2)], { type: "application/json" }),
    );
    const link = document.createElement("a");
    link.href = url;
    link.download = model.name.replace(/\.[^.]+$/, "") + suffix;
    link.click();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
}

function exportBindings() {
    const bindings = markers
        .filter((marker) => marker.firepoint)
        .map((marker) => ({ firepoint: marker.firepoint, xyz: marker.xyz }));
    if (new Set(bindings.map((binding) => binding.firepoint)).size !== bindings.length) {
        status("Give each exported marker a different MW3 firepoint ID.");
        return;
    }
    downloadJson({ schema: "mw3-gameplay-firepoints-v1", model, bindings }, ".mw3-firepoints.json");
    status("Saved MW3 bindings. Build the gameplay pack with the local export helper.");
}

function exportHeadlights() {
    const draft = validateDraft({ schema, model, axis: axis(), markers }, model);
    if (!draft) {
        status("Fix the model axes or headlight aim before exporting.");
        return;
    }
    downloadJson(headlightExport(draft), ".mw3-headlights.json");
    status("Exported headlight positions and aim in model coordinates.");
}

function installAimHandle() {
    const handle = get("aim-handle");
    let drag = null;

    function projectedTip() {
        return new THREE.Vector3()
            .fromArray(selected.xyz)
            .addScaledVector(new THREE.Vector3().fromArray(selected.direction), radius * 0.5)
            .project(camera);
    }

    function writeAim(direction) {
        selected.direction = direction;
        aimArrow.setDirection(new THREE.Vector3().fromArray(direction));
        aimCoordinates.forEach((input, i) => {
            input.value = direction[i];
        });
    }

    function finish(cancel) {
        const old = drag;
        drag = null;
        if (handle.hasPointerCapture(old.id)) handle.releasePointerCapture(old.id);
        if (cancel || selected !== old.marker) {
            old.marker.direction = old.original;
        }
        if (selected === old.marker) {
            writeAim(old.marker.direction);
            if (cancel) {
                status("Headlight aim restored.");
            } else {
                status("Headlight aim updated.");
            }
        }
    }

    handle.addEventListener("pointerdown", (event) => {
        if (event.button === 0 && event.isPrimary && !drag && selected?.direction && !mode) {
            event.preventDefault();
            const bounds = renderer.domElement.getBoundingClientRect();
            if (bounds.width === 0 || bounds.height === 0) return;
            const tip = projectedTip();
            drag = {
                id: event.pointerId,
                marker: selected,
                original: selected.direction.slice(),
                depth: tip.z,
                offsetX: event.clientX - bounds.left - ((tip.x + 1) * bounds.width) / 2,
                offsetY: event.clientY - bounds.top - ((1 - tip.y) * bounds.height) / 2,
            };
            handle.setPointerCapture(event.pointerId);
        }
    });

    window.addEventListener("pointermove", (event) => {
        if (drag && drag.id === event.pointerId && selected === drag.marker && !mode) {
            const bounds = renderer.domElement.getBoundingClientRect();
            if (bounds.width === 0 || bounds.height === 0) return;
            const x = (2 * (event.clientX - bounds.left - drag.offsetX)) / bounds.width - 1;
            const y = 1 - (2 * (event.clientY - bounds.top - drag.offsetY)) / bounds.height;
            const target = new THREE.Vector3(x, y, drag.depth).unproject(camera);
            const direction = normalizeDirection(
                target.sub(new THREE.Vector3().fromArray(drag.marker.xyz)).toArray(),
            );
            if (direction) {
                writeAim(direction);
            }
        }
    });

    window.addEventListener("pointerup", (event) => {
        if (drag && drag.id === event.pointerId) {
            finish(false);
        }
    });

    window.addEventListener("pointercancel", (event) => {
        if (drag && drag.id === event.pointerId) {
            finish(true);
        }
    });

    handle.addEventListener("lostpointercapture", (event) => {
        if (drag && drag.id === event.pointerId) {
            finish(true);
        }
    });

    window.addEventListener("keydown", (event) => {
        if (event.key === "Escape" && drag) {
            finish(true);
        }
    });

    return function draw() {
        if (drag && (!selected || selected !== drag.marker || mode)) {
            finish(true);
        }
        handle.hidden = !selected?.direction || mode;
        if (selected?.direction && !mode) {
            const tip = projectedTip();
            const clipped =
                Math.abs(tip.x) > 1 ||
                Math.abs(tip.y) > 1 ||
                Math.abs(tip.z) > 1 ||
                ![tip.x, tip.y, tip.z].every(Number.isFinite);
            handle.hidden = clipped && !drag;
            handle.style.left = (tip.x + 1) * 50 + "%";
            handle.style.top = (1 - tip.y) * 50 + "%";
        }
    };
}

const drawAimHandle = installAimHandle();

function draw() {
    if (modelRoot) {
        camera.updateMatrixWorld();
        drawAimHandle();
        const projection = new THREE.Vector3();
        pins.forEach((pin, i) => {
            projection.fromArray(markers[i].xyz).project(camera);
            pin.hidden =
                Math.max(Math.abs(projection.x), Math.abs(projection.y), Math.abs(projection.z)) >
                1;
            pin.style.left = (projection.x + 1) * 50 + "%";
            pin.style.top = (1 - projection.y) * 50 + "%";
        });
    }
    renderer.render(scene, camera);
}

for (const id of ["up", "forward"]) {
    const input = get(id);
    input.append(...axisNames.map((name) => new Option(name, name)));
    input.addEventListener("change", () => {
        const other = get(id === "up" ? "forward" : "up").value;
        if (input.value[1] === other[1]) {
            input.value = input.dataset.previous;
            status("Up and forward must use different axes.");
            return;
        }
        input.dataset.previous = input.value;
        showView("orbit");
    });
    input.addEventListener("focus", () => {
        input.dataset.previous = input.value;
    });
}
setAxis({ up: "+Y", forward: "+Z", units: 1 });

for (const [id, handler] of [
    ["model-file", openModel],
    ["draft-file", openDraft],
]) {
    get(id).addEventListener("change", (event) => {
        const file = event.target.files[0];
        event.target.value = "";
        handler(file);
    });
}
for (const button of document.querySelectorAll("[data-view]")) {
    button.addEventListener("click", () => showView(button.dataset.view));
}
get("add").addEventListener("click", () => {
    setMode("add");
    status("Click a surface to add a marker. Press Esc to cancel.");
});
get("add-headlight").addEventListener("click", () => {
    setMode("add-headlight");
    status("Click a surface to place the headlight. Press Esc to cancel.");
});
get("aim-headlight").addEventListener("click", () => {
    setMode("aim");
    status("Click a surface in the desired direction. Press Esc to cancel.");
});
get("apply-aim").addEventListener("click", () => {
    if (!selected?.direction) return;
    const direction = normalizeDirection(aimCoordinates.map((field) => field.valueAsNumber));
    if (!direction) {
        status("Enter three numbers and a nonzero aim vector.");
        return;
    }
    selected.direction = direction;
    select(selected);
    status("Headlight aim updated.");
});
get("move").addEventListener("click", () => {
    setMode("move");
    status("Click the marker’s new surface position. Press Esc to cancel.");
});
get("markers").addEventListener("change", (event) =>
    select(markers.find((marker) => marker.id === event.target.value)),
);
get("label").addEventListener("change", (event) => {
    selected.label = event.target.value;
    refresh();
});
get("firepoint").addEventListener("change", (event) => {
    const firepoint = normalizeNodeName(event.target.value);
    if (firepoint && !firepointPattern.test(firepoint)) {
        status("Enter an existing ID such as firepoint01.");
    } else {
        selected.firepoint = firepoint || undefined;
    }
    refresh();
});
coordinates.forEach((input, i) =>
    input.addEventListener("change", () => {
        if (Number.isFinite(input.valueAsNumber) && selected.xyz[i] !== input.valueAsNumber) {
            selected.xyz[i] = input.valueAsNumber;
            selected.node = null;
        }
        refresh();
    }),
);
get("remove").addEventListener("click", () => {
    const index = markers.indexOf(selected);
    markers.splice(index, 1);
    select(markers[Math.min(index, markers.length - 1)] ?? null);
});
get("save").addEventListener("click", saveDraft);
get("export-mw3").addEventListener("click", exportBindings);
get("export-headlights").addEventListener("click", exportHeadlights);
window.addEventListener("keydown", (event) => {
    if (event.key === "Escape" && mode) {
        setMode(null);
        status("Placement canceled.");
    }
});
refresh();

try {
    renderer = new THREE.WebGLRenderer({ antialias: true, alpha: true });
    renderer.setPixelRatio(Math.min(window.devicePixelRatio || 1, 2));
    renderer.outputEncoding = THREE.sRGBEncoding;
    viewport.prepend(renderer.domElement);
    renderer.domElement.addEventListener("pointerdown", (event) => {
        pressing = { id: event.pointerId, x: event.clientX, y: event.clientY };
    });
    renderer.domElement.addEventListener("pointerup", place);
    renderer.domElement.addEventListener("pointercancel", () => {
        pressing = null;
    });
    new ResizeObserver(() => {
        const { width, height } = viewport.getBoundingClientRect();
        if (!width || !height) return;
        camera.aspect = width / height;
        camera.updateProjectionMatrix();
        renderer.setSize(width, height, false);
    }).observe(viewport);
    renderer.setAnimationLoop(draw);
} catch (error) {
    get("model-file").disabled = true;
    status("This browser could not start WebGL.");
}
