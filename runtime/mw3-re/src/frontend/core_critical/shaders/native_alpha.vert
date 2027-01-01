#version 450
#extension GL_EXT_spirv_intrinsics : require
#extension GL_EXT_control_flow_attributes : require
#extension GL_ARB_gpu_shader_fp64 : require
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require
#extension GL_GOOGLE_include_directive : require
spirv_execution_mode(extensions = ["SPV_KHR_float_controls"], capabilities = [4467], 4462, 32);
spirv_execution_mode(extensions = ["SPV_KHR_float_controls"], capabilities = [4464], 4459, 32);
spirv_execution_mode(extensions = ["SPV_KHR_float_controls"], capabilities = [4466], 4461, 32);
bool bad=false;
#include "native_alpha_math.glsl"
// Compute output is the native TL ABI in the producer's original canvas.
// Canvas conversion happens here, so sorted packets survive scene flush/resize.
layout(location=0) in vec4 position;
layout(location=1) in uint diffuse;
layout(location=2) in uint specular;
layout(location=3) in vec2 uv;
layout(location=0) out vec2 uvPerspective;
layout(location=1) noperspective out vec2 uvAffine;
layout(location=2) out vec4 colorSmooth;
layout(location=3) flat out vec4 colorFlat;
layout(location=4) out vec4 specularSmooth;
layout(location=5) flat out vec4 specularFlat;
layout(location=10) out vec4 fogFactors;
layout(location=11) out vec4 radialEye;
layout(location=12) out vec3 radialScreen;
layout(push_constant) uniform Push {
    vec4 target; vec4 fogColor; vec4 factor; uvec4 mode;
    vec4 radialProjection; vec4 softEdge; vec4 canvas;
} draw;
vec4 unpack(uint c) {
    return vec4((c>>16)&255u,(c>>8)&255u,c&255u,c>>24)/255.0;
}
void main() {
    precise vec2 shifted=position.xy-draw.canvas.xy;
    precise vec2 scaled=shifted*draw.target.xy;
    precise vec2 screen=vec2(isinf(scaled.x) ? scaled.x:exactDivide(scaled.x,draw.canvas.z),
                            isinf(scaled.y) ? scaled.y:exactDivide(scaled.y,draw.canvas.w));
    float w=1.0/position.w;
    vec2 ndc=(screen+draw.target.z)/draw.target.xy*2.0-1.0;
    gl_Position=vec4(ndc*w,position.z*w,w);
    vec2 offset=(screen-draw.radialProjection.zw)*draw.radialProjection.xy;
    radialScreen=gl_Position.xyw;
    radialEye=vec4(offset,draw.target.w,position.z)*w;
    gl_PointSize=1.0;
    uvPerspective=uvAffine=uv;
    colorSmooth=colorFlat=unpack(diffuse);
    specularSmooth=specularFlat=unpack(specular);
    fogFactors=vec4(0.0);
}
