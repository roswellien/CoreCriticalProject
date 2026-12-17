"use strict";

const emissionDecoder = new TextDecoder();

function emissionName(buffer, offset) {
    return emissionDecoder.decode(new Uint8Array(buffer, offset, 32)).split("\0", 1)[0];
}

function readEmissionTextures(buffer, batchCount) {
    const view = new DataView(buffer);
    const uint = (offset) => view.getUint32(offset, true);
    let offset = 16 + batchCount * 4;
    if (
        buffer.byteLength < offset ||
        emissionDecoder.decode(new Uint8Array(buffer, 0, 8)) !== "BWTEX1\0\0" ||
        uint(8) !== batchCount
    ) {
        throw new Error("Choose the matching BWTEX1 color texture.");
    }
    const count = uint(12);
    if (count < 1 || count > 64) throw new Error("Invalid color material count.");
    const indices = Array.from({ length: batchCount }, (_, index) => uint(16 + index * 4));
    if (indices.some((index) => index >= count)) throw new Error("Invalid color material index.");
    const materials = [];
    for (let index = 0; index < count; ++index) {
        if (offset + 48 > buffer.byteLength) throw new Error("Truncated color material header.");
        const name = emissionName(buffer, offset);
        const width = uint(offset + 32);
        const height = uint(offset + 36);
        offset += 48;
        const pixels = width * height;
        if (
            width < 1 ||
            height < 1 ||
            width > 4096 ||
            height > 4096 ||
            offset + pixels * 2 > buffer.byteLength
        ) {
            throw new Error("Invalid color material dimensions.");
        }
        materials.push({ name, width, height, offset, texture: null });
        offset += pixels * 2;
    }
    if (offset !== buffer.byteLength) throw new Error("Unexpected trailing color data.");

    return indices.map((index) => {
        const material = materials[index];
        if (material.texture) return material;
        const { width, height, offset } = material;
        const data = new Uint8Array(width * height * 4);
        for (let index = 0; index < width * height; ++index) {
            const pixel = view.getUint16(offset + index * 2, true);
            const red = (pixel >> 11) & 31;
            const green = (pixel >> 5) & 63;
            const blue = pixel & 31;
            data[index * 4] = (red << 3) | (red >> 2);
            data[index * 4 + 1] = (green << 2) | (green >> 4);
            data[index * 4 + 2] = (blue << 3) | (blue >> 2);
            data[index * 4 + 3] = 255;
        }
        const texture = new THREE.DataTexture(data, width, height, THREE.RGBAFormat);
        texture.encoding = THREE.sRGBEncoding;
        texture.magFilter = THREE.LinearFilter;
        texture.minFilter = THREE.LinearFilter;
        texture.needsUpdate = true;
        material.texture = texture;
        return material;
    });
}

function readEmissionModel(meshBuffer, textureBuffer) {
    const view = new DataView(meshBuffer);
    const uint = (offset) => view.getUint32(offset, true);
    if (
        meshBuffer.byteLength < 64 ||
        emissionDecoder.decode(new Uint8Array(meshBuffer, 0, 8)) !== "BWMESH4\0"
    ) {
        throw new Error("Choose a prepared BWMESH4 model.");
    }
    const [batchCount, boneCount, refCount] = [uint(8), uint(12), uint(16)];
    if (
        batchCount < 1 ||
        batchCount > 256 ||
        boneCount < 1 ||
        boneCount > 256 ||
        refCount < 1 ||
        refCount > 128 ||
        uint(20) > 3
    ) {
        throw new Error("Invalid prepared mesh counts or flags.");
    }
    let offset = 64 + boneCount * 196 + refCount * 160;
    if (offset > meshBuffer.byteLength) throw new Error("Truncated prepared model rig.");
    const matrices = Array.from({ length: boneCount }, (_, index) => {
        const start = 64 + 196 * index + 68;
        const values = Array.from({ length: 16 }, (_, coordinate) =>
            view.getFloat64(start + coordinate * 8, true),
        );
        if (
            !values.every(Number.isFinite) ||
            values[12] !== 0 ||
            values[13] !== 0 ||
            values[14] !== 0 ||
            values[15] !== 1
        ) {
            throw new Error("Invalid rest transform.");
        }
        return new THREE.Matrix4().set(...values);
    });

    const colors = readEmissionTextures(textureBuffer, batchCount);
    const root = new THREE.Group();
    const batches = [];
    const point = new THREE.Vector3();
    const normal = new THREE.Vector3();
    let total = 0;
    for (let batch = 0; batch < batchCount; ++batch) {
        if (offset + 76 > meshBuffer.byteLength) throw new Error("Truncated prepared mesh batch.");
        const owner = emissionName(meshBuffer, offset);
        const bone = uint(offset + 64);
        const count = uint(offset + 68);
        const rigid = bone !== 0xffffffff;
        offset += 76;
        const indexStart = offset + count * 32;
        const end = indexStart + (rigid ? 0 : count * 4);
        total += count;
        if (
            !count ||
            count > 65535 ||
            count % 3 ||
            (rigid && bone >= boneCount) ||
            end > meshBuffer.byteLength ||
            total > 2_000_000
        ) {
            throw new Error("Invalid prepared mesh vertex data.");
        }
        const positions = new Float32Array(count * 3);
        const normals = new Float32Array(count * 3);
        const uvs = new Float32Array(count * 2);
        for (let index = 0; index < count; ++index) {
            const base = offset + index * 32;
            const values = Array.from({ length: 8 }, (_, coordinate) =>
                view.getFloat32(base + coordinate * 4, true),
            );
            if (!values.every(Number.isFinite)) throw new Error("Nonfinite prepared mesh vertex.");
            point.set(values[0], values[1], values[2]);
            normal.set(values[3], values[4], values[5]);
            if (!rigid) {
                const matrix = matrices[uint(indexStart + index * 4)];
                if (!matrix) throw new Error("Invalid prepared mesh bone index.");
                point.applyMatrix4(matrix);
                normal.transformDirection(matrix);
            }
            if (
                ![point.x, point.y, point.z].every((value) => Number.isFinite(Math.fround(value)))
            ) {
                throw new Error("Invalid model position after rest transform.");
            }
            point.toArray(positions, index * 3);
            normal.toArray(normals, index * 3);
            uvs[index * 2] = values[6];
            uvs[index * 2 + 1] = values[7];
        }
        offset = end;
        const geometry = new THREE.BufferGeometry();
        geometry.setAttribute("position", new THREE.BufferAttribute(positions, 3));
        geometry.setAttribute("normal", new THREE.BufferAttribute(normals, 3));
        geometry.setAttribute("uv", new THREE.BufferAttribute(uvs, 2));
        const { texture, name } = colors[batch];
        const material = new THREE.MeshStandardMaterial({ map: texture, side: THREE.DoubleSide });
        const mesh = new THREE.Mesh(geometry, material);
        if (rigid) {
            mesh.matrixAutoUpdate = false;
            mesh.matrix.copy(matrices[bone]);
        }
        root.add(mesh);
        batches.push({ mesh, owner, material: name, rigid });
    }
    if (offset !== meshBuffer.byteLength) throw new Error("Unexpected trailing geometry data.");
    return { root, batches };
}
