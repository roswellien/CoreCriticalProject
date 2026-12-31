#include "mech3/dedicated_map_text.h"

#include <map>

#include "gamez/zreader/zreader.h"
#include "gamez/zutil/zutl_msg.h"
#include "gamez/zutil/zutl_path.h"

namespace mech3 {

namespace {
std::string reader_path(const DedicatedMap& map) {
  return std::string("zbd\\") + map.map.folder + "\\" + map.map.reader_file;
}

// The maps of patch 1.2 have their names in their own files, as the original's lobby reads them.
std::string name_in_map_files(const DedicatedMap& map) {
  if (!zrdr::open_archive(reader_path(map).c_str(), false)) return "";
  std::string name;
  if (zrdr::Node* info = zrdr::load("mpinfo.zrd")) {
    const char* const text = zrdr::get_string(info, "db_name");
    if (text != nullptr) name = text;
    zrdr::free_node(info);
  }
  zrdr::close_archives(false);
  return name;
}

std::string name_in_messages(int32_t message_id) {
  const zutl::Messages& messages = zutl::messages();
  const char* const text = messages.get_text ? messages.get_text(message_id) : nullptr;
  return text != nullptr ? text : "";
}
}  // namespace

std::string dedicated_map_name(const DedicatedMap& map) {
  // The lobby asks for it in every frame, and the files need to be read only once.
  static std::map<const DedicatedMap*, std::string> names_from_files;
  std::string name;
  if (map.map.message_id != kNoMapNameMessage) {
    name = name_in_messages(map.map.message_id);
  } else if (const auto known = names_from_files.find(&map); known != names_from_files.end()) {
    name = known->second;
  } else if (has_dedicated_map_files(map)) {
    name = name_in_map_files(map);
    names_from_files[&map] = name;
  }
  return name.empty() ? map.map.id : name;
}

bool has_dedicated_map_files(const DedicatedMap& map) {
  return zutl::exists(reader_path(map).c_str());
}

std::vector<std::string> next_map_lines(uint32_t map_key) {
  const DedicatedMap* const map = find_dedicated_map(map_key);
  if (map == nullptr) return {};
  const MapSize& size = map_size_of(map->km2);
  std::vector<std::string> lines = {
      "Next map: " + dedicated_map_name(*map),
      std::string(size.name) + ", recommended for " + std::to_string(size.recommended_players)};
  if (!has_dedicated_map_files(*map)) lines.push_back("Your game does not have this map.");
  return lines;
}

}  // namespace mech3
