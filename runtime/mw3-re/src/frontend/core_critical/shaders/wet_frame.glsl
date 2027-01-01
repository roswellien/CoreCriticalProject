// What the wet ground passes need to know about the whole screen, worked out
// once per frame and read by d3d_scene.frag (#1338): wet_prepare.comp writes
// the colours, and the CPU the tiles (wet_light_tiles.hpp).
// The including shader defines WET_FRAME_ACCESS (readonly or empty) first.
//
// litTiles has a bit for each part of the screen where an effect's light was
// drawn. A tile is also marked when a tile beside it is, so an unmarked tile
// means there is no light in it or within one tile's width of it.
const int kWetTileGrid = 256;  // tiles per row and per column
const int kWetTileWords = kWetTileGrid / 32;
layout(std430, set = WET_FRAME_SET, binding = 3) WET_FRAME_ACCESS buffer WetFrame {
    vec4 sceneSky;    // the sky's average colour; w is 0 when no sampled point saw the sky
    vec4 effectsSky;  // the same, of the effects mask's lights
    uint litTiles[kWetTileGrid * kWetTileWords];
} wetFrame;
bool wetTileLit(ivec2 tile) {
    uint word = wetFrame.litTiles[tile.y * kWetTileWords + tile.x / 32];
    return ((word >> uint(tile.x % 32)) & 1u) != 0u;
}
// 64 pixels, or more where a very large render would not fit the grid.
int wetTileSize(ivec2 screen) {
    return max(64, (max(screen.x, screen.y) + kWetTileGrid - 1) / kWetTileGrid);
}
