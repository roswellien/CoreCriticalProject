#pragma once

// Ours: the browser trial's install from the disc (docs/web-trial.md, Disc images).
namespace upgrades {

// When the page asked for an install (the player picked the disc): mech3::setup::install_from_disc from the
// picked disc at /src into /install, the page told how it went; 0 when installed, 1 when not. -1 when no install
// was asked for.
int web_install_if_asked();

}  // namespace upgrades
