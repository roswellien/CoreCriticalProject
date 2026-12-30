#pragma once
#include <cstdint>
#include <limits>
#include <vector>

#include "mech3/missile_exhaust.h"
#include "platform/blast_sheets.h"
#include "platform/render3d.h"

// Ours (#939): the modern big blast's game side. The original game shows a
// big blast (a mech's death, a building going up) as one flat flipbook sprite,
// the nuke* frames. With the Core Critical renderer the sprite is hidden and
// this draws a particle explosion in its place: a flash, a billowing fireball,
// sparks thrown on arcs, a dust ring along the ground and rising smoke.
//
// It never writes game state. A blast starts in one of two ways: the game
// starts a death or explosion effect script (its name says what exploded,
// blast_type_for), or the renderer reports a blast sprite it hid
// (Render3D::take_blasts). Everything after that is a closed-form function of
// the time since the start, so pausing freezes the blast and the main and zoom
// views draw the same particles.
namespace zeff { struct AnimDef; }

namespace mech3 {

// What exploded: reported by the game's death code, read from the effect
// script that started, or a blast sprite the renderer saw, which says nothing
// more (Sprite). Each type has its own size and look (style_for in blast.cpp).
enum class BlastType : uint8_t {
  None,       // not a death or explosion script
  Sprite,     // a blast sprite the renderer saw, with no script to tell more
  Component,  // a mech's arm or leg blown off: *_rarm_destroy, *_lthigh_mdestroy
  Vehicle,    // a vehicle's death: *_explode (truck_explode)
  Structure,  // a building, turret or target: destroy_* (destroy_comm_radar)
  MechFall,   // a mech dying and falling: <mech>_disable, mech_disable01, mech_deathfall
  MechBlast,  // a mech exploding where it stands (its reactor going critical:
              // the centre torso destroyed outright, Mech::killed_by_nuke):
              // madcat_destroy, mech_destroy01
};

// The type of blast an effect script's name means, from the names in the
// shipped anim data (local mod cache: anim.zrd, anim_<mech>.zrd, aiv.zrd).
BlastType blast_type_for(const char* script_name);

// The radius, in world units, a blast of this type is drawn at, when no
// sprite says how big it is.
float blast_radius_for(BlastType type);

// A death the game reported directly: a vehicle or field base dying, a turret
// destroyed, a mech dying or losing an arm or leg. `world_node` (a
// zcls::Node*) is where it happened. These calls cover deaths whose scripts
// have names no pattern can tell (a vehicle's death script is named in its
// own record: truck_explode, apc) or that draw no blast sprite.
//
// `follow_node`, when given, is a node the blast stays with after it starts:
// a mech's torso when it dies, or the torso or hip a lost arm or leg came
// off. The blast keeps its starting distance from that node, so the fire and
// smoke go down with a falling mech and walk on with one that lost an arm,
// instead of hanging where it was (owner, 2026-12-12). The offset is kept in
// the node's own frame, so it turns and tips with the node: a lost arm's smoke
// stays at that shoulder when the mech turns round. The node must live as
// long as the mission; a mech's parts do (its wreck stays).
void blast_object_died(BlastType type, void* world_node, void* follow_node = nullptr);

// The effect system's hook (zeff::AnimRunHooks::started): remember a death or
// explosion script that began, for the next draw_blasts to place, and tell the
// renderer its name for the exit log.
void blast_script_started(zeff::AnimDef* def);

// A blast being drawn: what the renderer reported and when it was taken, in
// ztimer's scaled seconds.
struct ActiveBlast {
  platform::Blast blast;
  float start = 0;
  BlastType type = BlastType::Sprite;
  // The node the blast moves with (a zcls::Node*), or null for one that
  // stays where it started, and the blast's place in that node's frame.
  void* follow = nullptr;
  float follow_local[3] = {};
  // Started by a death the game reported (blast_object_died), not a script
  // or a sprite.
  bool from_death = false;
  // What died, for a death the game reported: a second report of it is this
  // blast. Only compared, never read.
  void* source = nullptr;
  // The ground under the blast where it started, kept while it follows a
  // node; not a number for the old estimate from its place (0.6 R under it).
  float ground = std::numeric_limits<float>::quiet_NaN();
  // The game still draws this wreck's fire (Render3D::burning_fires): its
  // flames keep burning past kBlastLifetime, under rising smoke.
  bool wreck_burning = false;
};

// Whether two reported deaths are always separate blasts: each vehicle,
// field base, turret or building that dies is its own object, so two of them
// dying close together (a convoy hit by one salvo) are two explosions, not
// one report twice (owner, 2026-12-12: vehicles only exploded sometimes).
// A mech's deaths are left to merge, as its arm was reported twice.
bool separate_deaths(BlastType earlier, BlastType later);

// Two reports of one blast: a death, its script and the sprite it draws. A
// new blast closer than this to one that started less than kSameBlastSeconds
// ago is the same blast and is dropped: kSameBlastPerRadius times the larger
// radius, and never less than kMinSameBlastDistance. A mech's lost arm was
// reported at the arm and again about a mech's width away (owner, 2026-12-09:
// two blasts for one arm), so the minimum covers a mech.
constexpr float kSameBlastPerRadius = 1.5f;
constexpr float kMinSameBlastDistance = 20.0f;
constexpr float kSameBlastSeconds = 1.5f;
bool same_blast(const ActiveBlast& earlier, const platform::Blast& later, float now);

// How long a blast lasts, its last smoke included. After this it is dropped.
constexpr float kBlastLifetime = 12.0f;

// The particle kinds, by the UV range the shader reads them from (u = base +
// corner). The missile exhaust uses u 0..1 and 2..3 (kFlameGlowU).
constexpr float kBlastFireU = 4.0f;   // a fire puff or the flash: adds light
constexpr float kBlastSmokeU = 6.0f;  // a smoke or dust puff: blended
constexpr float kBlastSparkU = 8.0f;  // a spark streak: adds light
// A frame of an explosion flipbook sheet (platform/blast_sheets.h): u is
// kBlastSheetU plus the frame's place across the sheet, 0..1.
constexpr float kBlastSheetU = 16.0f;

// One particle ready to queue: its screen polygon, whether it adds light
// (BlastFire), is blended (BlastSmoke) or is a sheet frame (BlastSheet, with
// its sheet), and its distance from the camera.
struct BlastParticle {
  FlameFan fan;
  platform::EffectSpriteKind kind = platform::EffectSpriteKind::None;
  std::uint8_t sheet = 0;
  float depth = 0;
};

// Every visible particle of one blast `now` seconds into ztimer's clock,
// seen through `view`. None before the blast starts or after kBlastLifetime.
// With `sheets` the fire, smoke and dust are frames of the explosion flipbook
// sheets (the renderer has them loaded); without, procedural puffs.
std::vector<BlastParticle> blast_particles(const ActiveBlast& blast, const FlameView& view, float now,
                                           bool sheets = false);

// Where a clip is `clip_seconds` after it started, played at its own speed:
// the frame (0 .. frames - 1) and how far to blend towards the next, 0..1.
// False before it starts and, unless it loops, after its last frame.
struct SheetFrame {
  int frame = 0;
  float blend = 0;
};
bool sheet_frame_at(platform::BlastSheet sheet, float clip_seconds, SheetFrame& out);

// The world render's puffer step, after the missile exhausts: when the
// renderer wants modern blasts, take the new ones, drop the finished ones and
// queue every live blast's particles as labelled transparent polygons.
void draw_blasts();

// Forget every blast and pending report: the mission is unloading, and the
// nodes and scripts they point at are about to be freed.
void clear_blasts();

// The blasts that move with this node (a zcls::Node*) stay where they are from now on.
// For a node that is freed while the mission goes on.
void blasts_let_go_of(const void* node);

}  // namespace mech3
