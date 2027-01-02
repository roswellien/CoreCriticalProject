#pragma once

#include "gamez/zutil/zutl_path.h"
#include "mech3/mission.h"
#include "platform/map_lighting.hpp"

#include <array>
#include <cstdio>
#include <memory>

namespace mech3 {
// Ours (#1019): never search a stock world or reuse the preceding mission's profile.
inline void load_map_lighting(int32_t world_index, bool loaded) {
  platform::map_lighting().reset();
  if (!loaded || world_index < 9 || world_index >= mission_dir_count()) return;
  const std::string world = mission_dir(world_index);
  if (world.empty() || world.find_first_not_of(
          "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != std::string::npos)
    return;
  const std::string path = "zbd/" + world + "/mission-lighting.bin";
  // Use the same mounted gameplay roots as the world's reader, never its base's folder.
  if (zutl::find(path.c_str()).empty()) return;
  try {
    std::unique_ptr<std::FILE, decltype(&std::fclose)> file(
        zutl::open(path.c_str(), "rb"), &std::fclose);
    if (!file) throw std::runtime_error("cannot open map lighting");
    std::array<uint8_t, 4097> buffer{};
    const size_t count = std::fread(buffer.data(), 1, buffer.size(), file.get());
    if (count > 4096 || std::ferror(file.get()))
      throw std::runtime_error("unreadable or oversized map lighting");
    platform::map_lighting() = platform::decode_map_lighting(
        std::vector<uint8_t>(buffer.begin(), buffer.begin() + count));
  } catch (const std::exception& error) {
    std::fprintf(stderr, "mw3: %s: %s; using base lighting\n", path.c_str(), error.what());
  }
}
}  // namespace mech3
