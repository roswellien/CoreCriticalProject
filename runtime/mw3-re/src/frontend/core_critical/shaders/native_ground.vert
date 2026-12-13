#version 450
// Ours (#1006, prototype): vertex stage of the tessellated ground. Only passes
// the patch corners on; native_ground.tese places and projects the points.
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
