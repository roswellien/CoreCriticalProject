"use strict";

function readPreparedMesh(buffer) {
    const view = new DataView(buffer);
    const uint = (offset) => view.getUint32(offset, true);
    if (
        buffer.byteLength < 64 ||
        new TextDecoder().decode(new Uint8Array(buffer, 0, 8)) !== "BWMESH4\0"
    ) {
        throw new Error("Choose a prepared BWMESH4 model.");
    }
    const [batches, bones, refs] = [uint(8), uint(12), uint(16)];
    if (batches < 1 || batches > 256 || bones < 1 || bones > 256 || refs < 1 || refs > 128) {
        throw new Error("Invalid prepared mesh counts.");
    }
    // Skip the BWMESH4 header, bone records and named control references before
    // reading batches. Bone matrices at +68 use f64 to preserve rest-frame precision.
    let offset = 64 + bones * 196 + refs * 160;
    if (offset > buffer.byteLength) throw new Error("Truncated prepared model rig.");
    const matrices = Array.from({ length: bones }, (_, i) => {
        const start = 64 + 196 * i + 68;
        const values = Array.from({ length: 16 }, (_, j) => view.getFloat64(start + j * 8, true));
        if (
            !values.every(Number.isFinite) ||
            values[12] !== 0 ||
            values[13] !== 0 ||
            values[14] !== 0 ||
            values[15] !== 1
        )
            throw new Error("Invalid rest transform.");
        return new THREE.Matrix4().set(...values);
    });
    const point = new THREE.Vector3();
    const vertices = [];
    for (let batch = 0; batch < batches; batch++) {
        // Each 76-byte batch header precedes 32-byte interleaved vertices.
        // 0xffffffff marks a skinned batch with trailing per-vertex bone indices;
        // treating it as a rigid bone index would apply the wrong rest frame.
        if (offset + 76 > buffer.byteLength) throw new Error("Truncated prepared mesh batch.");
        const bone = uint(offset + 64);
        const count = uint(offset + 68);
        offset += 76;
        const indexStart = offset + count * 32;
        const end = indexStart + (bone === 0xffffffff ? count * 4 : 0);
        if (
            !count ||
            count % 3 ||
            end > buffer.byteLength ||
            vertices.length / 3 + count > 2_000_000
        ) {
            throw new Error("Invalid prepared mesh vertex data.");
        }
        for (let i = 0; i < count; i++) {
            const matrix = matrices[bone === 0xffffffff ? uint(indexStart + i * 4) : bone];
            if (!matrix) throw new Error("Invalid prepared mesh bone index.");
            const vertex = offset + i * 32;
            // Positions stay in donor model units; rest matrices map bone-local
            // points to donor world space, matching exported marker coordinates.
            point
                .set(
                    view.getFloat32(vertex, true),
                    view.getFloat32(vertex + 4, true),
                    view.getFloat32(vertex + 8, true),
                )
                .applyMatrix4(matrix);
            if (
                ![point.x, point.y, point.z].every((value) => Number.isFinite(Math.fround(value)))
            ) {
                throw new Error("Invalid prepared mesh position.");
            }
            vertices.push(point.x, point.y, point.z);
        }
        offset = end;
    }
    if (offset !== buffer.byteLength)
        throw new Error("Unexpected prepared mesh data after the last batch.");
    const geometry = new THREE.BufferGeometry();
    geometry.setAttribute("position", new THREE.Float32BufferAttribute(vertices, 3));
    geometry.computeVertexNormals();
    return new THREE.Mesh(
        geometry,
        new THREE.MeshStandardMaterial({ color: 0x586c80, side: THREE.DoubleSide }),
    );
}
