#version 450
#extension GL_GOOGLE_include_directive : require
// Ours (#1006, prototype): per-edge tessellation factors of the ground,
// from each edge's own end points' distance to the camera (see
// ground_tessellation.glsl for why shared edges then match exactly).
#include "ground_tessellation.glsl"
layout(vertices=3) out;
layout(location=0) in vec3 cornerPosition[];
layout(location=1) in vec3 cornerNormal[];
layout(location=2) in vec2 cornerUv[];
layout(location=0) out vec3 patchPosition[];
layout(location=1) out vec3 patchNormal[];
layout(location=2) out vec2 patchUv[];
// The model push block of native_geometry.vert.
layout(push_constant) uniform ModelPush {
    vec4 target; vec4 fogColor; vec4 factor; uvec4 mode;
    vec4 camera0; vec4 camera1; vec4 camera2; vec4 projection;
} draw;

vec3 cameraSpace(vec3 position) {
    vec4 p = vec4(position, 1.0);
    return vec3(dot(draw.camera0, p), dot(draw.camera1, p), dot(draw.camera2, p));
}

float edgeFactor(int first, int second, vec3 cameraFirst, vec3 cameraSecond) {
    precise vec3 middle = (cameraFirst + cameraSecond) * 0.5;
    precise float distance = length(middle);
    precise float edgeLength = length(cornerPosition[first] - cornerPosition[second]);
    return groundEdgeFactor(edgeLength, distance);
}

// True when all three corners lie more than `margin` metres outside one side
// of the view (the same projection as native_ground.tese): the patch cannot
// show even displaced, so it need not be tessellated or drawn.
bool outsideView(vec3 c0, vec3 c1, vec3 c2, float margin) {
    // On screen, camera.x / camera.z lies between the two values of
    // (+-1 - centre.x) / scale.x, and likewise for y.
    vec2 scale = 2.0 * draw.projection.xy * draw.target.z / draw.target.xy;
    vec2 centre = (draw.projection.zw + vec2(0.5)) / draw.target.xy * 2.0 - 1.0;
    for (int axis = 0; axis < 2; ++axis) {
        float edgeA = (-1.0 - centre[axis]) / scale[axis];
        float edgeB = (1.0 - centre[axis]) / scale[axis];
        float low = min(edgeA, edgeB), high = max(edgeA, edgeB);
        // Signed distances to the planes axis = low * z and axis = high * z
        // (positive inside).
        float lowLength = sqrt(1.0 + low * low), highLength = sqrt(1.0 + high * high);
        if ((c0[axis] - low * c0.z) / lowLength < -margin &&
            (c1[axis] - low * c1.z) / lowLength < -margin &&
            (c2[axis] - low * c2.z) / lowLength < -margin)
            return true;
        if ((high * c0.z - c0[axis]) / highLength < -margin &&
            (high * c1.z - c1[axis]) / highLength < -margin &&
            (high * c2.z - c2[axis]) / highLength < -margin)
            return true;
    }
    return false;
}

void main() {
    patchPosition[gl_InvocationID] = cornerPosition[gl_InvocationID];
    patchNormal[gl_InvocationID] = cornerNormal[gl_InvocationID];
    patchUv[gl_InvocationID] = cornerUv[gl_InvocationID];
    if (gl_InvocationID != 0)
        return;
    precise vec3 camera0 = cameraSpace(cornerPosition[0]);
    precise vec3 camera1 = cameraSpace(cornerPosition[1]);
    precise vec3 camera2 = cameraSpace(cornerPosition[2]);
    // A patch wholly behind the eye (camera z is forward) or outside the view
    // cannot be seen, even displaced: a zero factor drops it. Its neighbours
    // still draw their side of a shared edge, and nothing of it is visible,
    // so no gap can show.
    if (max(camera0.z, max(camera1.z, camera2.z)) < -1.0 ||
        outsideView(camera0, camera1, camera2, kGroundMaxDisplacement + 0.5)) {
        gl_TessLevelOuter[0] = gl_TessLevelOuter[1] = gl_TessLevelOuter[2] = 0.0;
        gl_TessLevelInner[0] = 0.0;
        return;
    }
    // Outer level k belongs to the edge opposite corner k.
    gl_TessLevelOuter[0] = edgeFactor(1, 2, camera1, camera2);
    gl_TessLevelOuter[1] = edgeFactor(2, 0, camera2, camera0);
    gl_TessLevelOuter[2] = edgeFactor(0, 1, camera0, camera1);
    gl_TessLevelInner[0] =
        max(gl_TessLevelOuter[0], max(gl_TessLevelOuter[1], gl_TessLevelOuter[2]));
}
