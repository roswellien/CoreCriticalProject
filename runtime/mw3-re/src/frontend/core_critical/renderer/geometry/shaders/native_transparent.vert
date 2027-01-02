#version 450
// Native transparent packets have packed uniform TL attributes and no opaque
// sun/skin/fog descriptor set. Keep this module independent of those bindings.
layout(location=0) in vec3 position;
layout(location=2) in vec2 uv;
layout(location=0) out vec2 uvPerspective;
layout(location=1) noperspective out vec2 uvAffine;
layout(location=2) out vec4 colorSmooth;
layout(location=3) flat out vec4 colorFlat;
layout(location=4) out vec4 specularSmooth;
layout(location=5) flat out vec4 specularFlat;
layout(location=10) out vec4 fogFactors;
layout(location=11) out vec4 radialEye;
layout(location=12) out vec3 radialScreen;
layout(push_constant) uniform ModelPush {
    vec4 target; vec4 fogColor; vec4 factor; uvec4 mode;
    vec4 camera0; vec4 camera1; vec4 camera2; vec4 projection;
} draw;
void main() {
    vec4 p = vec4(position, 1.0);
    vec3 camera = vec3(dot(draw.camera0,p), dot(draw.camera1,p), dot(draw.camera2,p));
    float w = camera.z / draw.target.z;
    vec2 centre = (draw.projection.zw + vec2(0.5)) / draw.target.xy * 2.0 - 1.0;
    vec2 clipXY = camera.xy * draw.projection.xy / draw.target.xy * 2.0 + centre * w;
    gl_Position = vec4(clipXY, 1.0, w);
    gl_ClipDistance[0] = camera.z - max(draw.target.z, draw.factor.a);
    gl_ClipDistance[1] = draw.target.w - camera.z;
    gl_PointSize = 1.0;
    radialScreen = gl_Position.xyw;
    radialEye = vec4(camera, float(draw.mode.x >> 16));
    uvPerspective = uvAffine = uv;
    float alpha = float((draw.mode.w >> 8) & 255u) / 255.0;
    colorSmooth = colorFlat = vec4(draw.factor.rgb, alpha);
    // Native visibility is quantized before queueing. A zero .w prevents the
    // fragment shader from replacing this byte with modern raw fog factors.
    specularSmooth = specularFlat = vec4(0.0, 0.0, 0.0, float(draw.mode.w & 255u) / 255.0);
    fogFactors = vec4(0.0);
}
