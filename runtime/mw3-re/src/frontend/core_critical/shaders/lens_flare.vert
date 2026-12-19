#version 450

layout(location = 0) out vec2 localPosition;
layout(location = 1) flat out vec4 color;
layout(location = 2) flat out uint shape;

struct Sprite {
    vec4 quad;
    vec4 tint;
    uvec4 options;
};
layout(std430, set = 0, binding = 3) readonly buffer History { float visibility[]; };
layout(std430, set = 0, binding = 4) readonly buffer Sprites { Sprite sprites[]; };

void main() {
    const vec2 quad[6] = vec2[6](
        vec2(-1, -1), vec2(1, -1), vec2(-1, 1),
        vec2(-1, 1), vec2(1, -1), vec2(1, 1));
    Sprite sprite = sprites[gl_InstanceIndex];
    localPosition = quad[gl_VertexIndex];
    color = vec4(sprite.tint.rgb, sprite.tint.a * visibility[sprite.options.x]);
    shape = sprite.options.y;
    vec2 uv = sprite.quad.xy + sprite.quad.zw * localPosition;
    gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);
}
