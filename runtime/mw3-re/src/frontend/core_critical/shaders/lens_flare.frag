#version 450

layout(location = 0) in vec2 localPosition;
layout(location = 1) flat in vec4 color;
layout(location = 2) flat in uint shape;
layout(location = 0) out vec4 added;

void main() {
    float r2 = dot(localPosition, localPosition);
    float envelope = max(0.0, 1.0 - r2);
    float profile = exp(-4.0 * r2) * envelope * envelope;
    if (shape == 1u) {
        float rim = (sqrt(r2) - 0.65) / 0.19;
        profile = (0.22 * profile + 0.78 * exp(-rim * rim)) * envelope;
    }
    added = vec4(color.rgb * (color.a * profile), 0.0);
}
