// Soft sprite edges and fireball brightness (#892, renderer/soft_sprite_edges.hpp),
// shared by d3d_scene.frag's MW34_SOFT_EDGES variant (unlit sprites) and
// sun_scene.frag (sprites that campaign haze routes through the lit shader).
//
// flags are the draw's mode bits: 1024 soft edge, 2048 additive (ONE, ONE),
// 4096 fireball. softEdge: x the camera's near plane in world units, y the
// fade distance, z the fireball brightness. depth is the scene depth copied
// before the sprite was drawn.
void applySoftSpriteEdge(uint flags, vec4 softEdge, sampler2D depth, inout vec3 rgb,
                         inout float alpha) {
    // An effect sprite fades over the last few metres before the surface
    // behind it instead of cutting off. Depth is near / distance (reversed).
    // Scene depth 0 behind the sprite is the cleared sky: nothing to meet.
    if ((flags & 1024u) != 0u && softEdge.x > 0.0 && softEdge.y > 0.0 && gl_FragCoord.z > 0.0) {
        float sceneDepth = texelFetch(depth, ivec2(gl_FragCoord.xy), 0).r;
        if (sceneDepth > 0.0) {
            float spriteDistance = softEdge.x / gl_FragCoord.z;
            float sceneDistance = softEdge.x / sceneDepth;
            float remaining = clamp((sceneDistance - spriteDistance) / softEdge.y, 0.0, 1.0);
            // Added light fades through its colour; blended sprites through alpha.
            if ((flags & 2048u) != 0u) rgb *= remaining;
            else alpha *= remaining;
        }
    }
    // Fire and explosion artwork at reduced brightness (kFireballBrightness).
    if ((flags & 4096u) != 0u) rgb *= softEdge.z;
}
