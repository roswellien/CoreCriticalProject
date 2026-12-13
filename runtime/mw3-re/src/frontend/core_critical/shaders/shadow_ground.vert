#version 450
// Ours (#1006, prototype): sun shadow depth pass of the tessellated ground.
// Passes the patch corners on to shadow_ground.tesc/.tese.
layout(location=0) in vec3 position;
layout(location=1) in vec3 normal;
layout(location=2) in vec2 uv;
layout(location=0) out vec3 cornerPosition;
layout(location=1) out vec3 cornerNormal;
layout(location=2) out vec2 cornerUv;
void main() {
    cornerPosition = position;
    cornerNormal = normal;
    cornerUv = uv;
}
