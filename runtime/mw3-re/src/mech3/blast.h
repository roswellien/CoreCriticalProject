#pragma once
#include <cstdint>
#include <vector>

#include "mech3/missile_exhaust.h"
#include "platform/render3d.h"

// Ours (#939): the modern big blast's game side. The original game shows a
// big blast (a mech's death, a building going up) as one flat flipbook sprite,
// the nuke* frames. With the Core Critical renderer the sprite is hidden and
// this draws a particle explosion in its place: a flash, a billowing fireball,
// sparks thrown on arcs, a dust ring along the ground and rising smoke.
//
// It never reads or writes game state. The renderer reports where each blast
// started and how big its sprite was (Render3D::take_blasts); everything after
// that is a closed-form function of the time since the start, so pausing
// freezes the blast and the main and zoom views draw the same particles.
namespace mech3 {

// A blast being drawn: what the renderer reported and when it was taken, in
// ztimer's scaled seconds.
struct ActiveBlast {
  platform::Blast blast;
  float start = 0;
};

// How long a blast lasts, its last smoke included. After this it is dropped.
constexpr float kBlastLifetime = 7.0f;

// The particle kinds, by the UV range the shader reads them from (u = base +
// corner). The missile exhaust uses u 0..1 and 2..3 (kFlameGlowU).
constexpr float kBlastFireU = 4.0f;   // a fire puff or the flash: adds light
constexpr float kBlastSmokeU = 6.0f;  // a smoke or dust puff: blended
constexpr float kBlastSparkU = 8.0f;  // a spark streak: adds light

// One particle ready to queue: its screen polygon, whether it adds light
// (BlastFire) or is blended (BlastSmoke), and its distance from the camera
// for drawing the blended ones far to near.
struct BlastParticle {
  FlameFan fan;
  platform::EffectSpriteKind kind = platform::EffectSpriteKind::None;
  float depth = 0;
};

// Every visible particle of one blast `now` seconds into ztimer's clock,
// seen through `view`. None before the blast starts or after kBlastLifetime.
std::vector<BlastParticle> blast_particles(const ActiveBlast& blast, const FlameView& view, float now);

// The world render's puffer step, after the missile exhausts: when the
// renderer wants modern blasts, take the new ones, drop the finished ones and
// queue every live blast's particles as labelled transparent polygons.
void draw_blasts();

}  // namespace mech3
