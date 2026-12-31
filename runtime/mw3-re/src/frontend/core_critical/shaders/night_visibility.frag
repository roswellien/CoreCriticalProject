#version 450
// Night Visibility (#1283): brightens the finished world before the HUD.
layout(set=0,binding=0) uniform sampler2D worldImage;
// shadowGain: how much brighter near-black becomes (night_visibility.hpp).
layout(push_constant) uniform NightVisibility { float shadowGain; float unused; } night;
layout(location=0) in vec2 uv;
layout(location=0) out vec4 outColor;

// Interleaved gradient noise (Jimenez 2014), 0 to 1.
float screenNoise(vec2 pixel) {
    return fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715))));
}

void main() {
    vec4 world = textureLod(worldImage, uv, 0.0);
    float peak = max(world.r, max(world.g, world.b));
    if (peak <= 0.0) {
        outColor = world;
        return;
    }
    // Scaling all channels by the brightest one's change keeps the hue.
    float scale = night.shadowGain / (1.0 + (night.shadowGain - 1.0) * peak);
    vec3 brightened = world.rgb * scale;
    // The world has 8 bits per channel, so one dark step becomes several after
    // the gain. Noise of up to half such a step hides the bands.
    float brightenedStep = max(scale - 1.0, 0.0) / 255.0;
    brightened += (screenNoise(gl_FragCoord.xy) - 0.5) * brightenedStep;
    outColor = vec4(clamp(brightened, 0.0, 1.0), world.a);
}
