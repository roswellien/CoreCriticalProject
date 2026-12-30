#pragma once
// Ours (#939): the explosion flipbook sheets a modern blast can draw with.
// Each sheet is one image of square frames, 8 across, read left to right and
// top to bottom: a fireball, smoke or dust clip rendered offline from a fluid
// simulation (local/explosion-assets-2026-12-09, round 4; never in Git). The
// game (mech3/blast.cpp) chooses which sheet each part of a blast plays and
// which frame; the renderer owns the textures.
#include <cstddef>
#include <cstdint>

namespace platform {

enum class BlastSheet : std::uint8_t {
  FireballRadial,   // a round fireball that cools into a rising smoke cloud
  FireballDome,     // a fireball sitting on the ground, under a smoke cap
  ReactorMushroom,  // the reactor going critical: a flash, then a mushroom cloud
  SmokeBillow,      // a dense grey cloud that billows out and thins away
  SmokeWisp,        // a pale plume that rises and breaks up
  DustBurst,        // a low bank of dust thrown out along the ground
  FlamesBurning,    // a fire burning on the ground; loops
};
constexpr std::size_t kBlastSheetCount = 7;

struct BlastSheetInfo {
  const char* file;     // in the sheet folder: an MW3H-v1 image (prepared_hud.h)
  int rows;             // of 8-frame rows; the image is 8 frames wide
  int frames;           // the last row may be short
  float seconds;        // how long the clip plays at the speed it was made for
  bool loops;           // plays again from the first frame after the last
  bool fire;            // shows fire, which the scene's light must not darken
  bool on_ground;       // its frames stand on the cell's bottom edge, not round its middle
};

constexpr int kBlastSheetColumns = 8;

// In BlastSheet order. Seconds are the suggested playback times the sheets
// were simulated for (each sheet's JSON, suggested_playback_seconds).
constexpr BlastSheetInfo kBlastSheets[kBlastSheetCount] = {
    {"fireball_radial.mw3h", 8, 64, 2.4f, false, true, false},
    {"fireball_dome.mw3h", 8, 64, 3.0f, false, true, true},
    {"reactor_mushroom.mw3h", 8, 64, 5.0f, false, true, true},
    {"smoke_billow.mw3h", 8, 64, 4.0f, false, false, false},
    {"smoke_wisp.mw3h", 8, 64, 4.5f, false, false, true},
    {"dust_burst.mw3h", 8, 64, 2.0f, false, false, true},
    {"flames_burning.mw3h", 4, 32, 1.6f, true, true, true},
};

inline const BlastSheetInfo& blast_sheet_info(BlastSheet sheet) {
  return kBlastSheets[static_cast<std::size_t>(sheet)];
}

}  // namespace platform
