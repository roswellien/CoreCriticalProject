#version 450

// Conservative GPU frustum and near/far visibility for static native indexed
// draws (renderer/geometry/shaders/native_geometry.vert). Writes one
// VkDrawIndexedIndirectCommand per candidate with instanceCount 0 or 1.
// Any uncertain, degenerate or nonfinite input stays visible.
layout(local_size_x = 64) in;

struct VisibilityCandidate {
    vec4 boundsMin;   // xyz = local AABB min, w = geometry_near
    vec4 boundsMax;   // xyz = local AABB max, w = 0
    vec4 camera0;     // model-to-camera row 0
    vec4 camera1;     // model-to-camera row 1
    vec4 camera2;     // model-to-camera row 2
    vec4 projection;  // fx_near, fy_near, cx, cy
    vec4 target;      // target_w, target_h, near_z, far_z
    uint indexCount;
    uint firstIndex;
    uint flags;       // bit 0: cached local bounds are valid and finite
    uint reserved;
};

struct DrawIndexedIndirectCommand {
    uint indexCount;
    uint instanceCount;
    uint firstIndex;
    int vertexOffset;
    uint firstInstance;
};

layout(set = 0, binding = 0, std430) readonly buffer VisibilityInputs {
    VisibilityCandidate candidates[];
};

layout(set = 0, binding = 1, std430) writeonly buffer IndirectCommands {
    DrawIndexedIndirectCommand commands[];
};

layout(push_constant) uniform VisibilityPush {
    uint count;
} push;

bool finiteFloat(float v) {
    return !isnan(v) && !isinf(v);
}

bool finiteVec3(vec3 v) {
    return finiteFloat(v.x) && finiteFloat(v.y) && finiteFloat(v.z);
}

bool finiteVec4(vec4 v) {
    return finiteVec3(v.xyz) && finiteFloat(v.w);
}

bool isCandidateVisible(VisibilityCandidate c) {
    if ((c.flags & 1u) == 0u) {
        return true;
    }
    if (!finiteVec4(c.boundsMin) || !finiteVec3(c.boundsMax.xyz) ||
        !finiteVec4(c.camera0) || !finiteVec4(c.camera1) || !finiteVec4(c.camera2) ||
        !finiteVec4(c.projection) || !finiteVec4(c.target)) {
        return true;
    }
    vec3 bmin = c.boundsMin.xyz;
    vec3 bmax = c.boundsMax.xyz;
    if (any(greaterThan(bmin, bmax))) {
        return true;
    }
    if (!(c.target.x > 0.0) || !(c.target.y > 0.0) || !(c.target.z > 0.0)) {
        return true;
    }
    float nearClip = max(c.target.z, c.boundsMin.w);
    float farClip = c.target.w;
    if (!finiteFloat(nearClip) || !finiteFloat(farClip) || !(farClip > nearClip)) {
        return true;
    }

    vec2 invTarget2 = vec2(2.0) / c.target.xy;
    vec2 centre = (c.projection.zw + vec2(0.5)) * invTarget2 - vec2(1.0);
    vec2 projScale = c.projection.xy * invTarget2;
    if (!finiteFloat(centre.x) || !finiteFloat(centre.y) ||
        !finiteFloat(projScale.x) || !finiteFloat(projScale.y)) {
        return true;
    }

    bool allNearOut = true;
    bool allFarOut = true;
    bool allLeftOut = true;
    bool allRightOut = true;
    bool allTopOut = true;
    bool allBottomOut = true;

    // Homogeneous clip planes are linear in local space, so testing all 8 AABB
    // corners is conservative even when a box crosses the eye plane (z = 0).
    for (uint corner = 0u; corner < 8u; ++corner) {
        vec3 localPos = vec3(
            (corner & 1u) != 0u ? bmax.x : bmin.x,
            (corner & 2u) != 0u ? bmax.y : bmin.y,
            (corner & 4u) != 0u ? bmax.z : bmin.z
        );
        vec4 p = vec4(localPos, 1.0);
        vec3 cam = vec3(dot(c.camera0, p), dot(c.camera1, p), dot(c.camera2, p));
        float w = cam.z / c.target.z;
        vec2 clipXY = cam.xy * projScale + centre * w;
        if (!finiteVec3(cam) || !finiteFloat(w) ||
            !finiteFloat(clipXY.x) || !finiteFloat(clipXY.y)) {
            return true;
        }
        float maxCoord = max(abs(cam.z), max(abs(w), max(abs(clipXY.x), abs(clipXY.y))));
        if (!finiteFloat(maxCoord) || maxCoord > 1e15) {
            return true;
        }

        float epsZ = 1e-3 + 1e-4 * (abs(cam.z) + abs(nearClip) + abs(farClip));
        float epsClip = 1e-3 * (1.0 + abs(w) + abs(clipXY.x) + abs(clipXY.y));
        if (!finiteFloat(epsZ) || !finiteFloat(epsClip)) {
            return true;
        }

        allNearOut = allNearOut && (cam.z < nearClip - epsZ);
        allFarOut = allFarOut && (cam.z > farClip + epsZ);
        allLeftOut = allLeftOut && (clipXY.x + w < -epsClip);
        allRightOut = allRightOut && (w - clipXY.x < -epsClip);
        allTopOut = allTopOut && (clipXY.y + w < -epsClip);
        allBottomOut = allBottomOut && (w - clipXY.y < -epsClip);
    }

    if (allNearOut || allFarOut || allLeftOut || allRightOut || allTopOut || allBottomOut) {
        return false;
    }
    return true;
}

void main() {
    uint idx = gl_GlobalInvocationID.x;
    if (idx >= push.count) {
        return;
    }
    VisibilityCandidate c = candidates[idx];
    bool visible = isCandidateVisible(c);

    DrawIndexedIndirectCommand cmd;
    cmd.indexCount = c.indexCount;
    cmd.instanceCount = visible ? 1u : 0u;
    cmd.firstIndex = c.firstIndex;
    cmd.vertexOffset = 0;
    cmd.firstInstance = 0u;
    commands[idx] = cmd;
}
