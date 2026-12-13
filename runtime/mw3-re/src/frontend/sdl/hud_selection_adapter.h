#pragma once

#include "frontend/sdl/gpu_hud.h"
#include "upgrades/hud/hud_startup.h"

namespace sdlfe {

// Converts the SDL-free HUD startup resolution into the GPU HUD's selection
// input. Returns an empty selection in original mode or without visuals.txt
// context, so original mode never reads or decodes pack HUD images.
HudArtworkSelection build_hud_artwork_selection(const mech3::HudStartupResult& startup);

}  // namespace sdlfe
