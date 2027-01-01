// What a pilot reads about a dedicated server's maps (dedicated_map_text.h), without game files.
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "check.h"
#include "gamez/zutil/zutl_msg.h"
#include "gamez/zutil/zutl_path.h"
#include "mech3/dedicated_map_text.h"
#include "program_harness.h"

namespace {
using Lines = std::vector<std::string>;

// A game whose only map file is that of c4mp2, and whose only text is that map's name.
struct SmallGame {
  SavedMounts mounts_before;
  zutl::Messages messages_before = zutl::messages();
  SmallGame() {
    const std::string root = temp_dir("dedicated_map_text");
    std::filesystem::create_directories(root + "/zbd/c4");
    std::ofstream(root + "/zbd/c4/readermp2.zbd") << "x";
    zutl::mounts() = zutl::Mounts{};
    zutl::mount(root);
    zutl::messages().get_text = [](int32_t id) { return id == 0x327 ? "The Gorge" : nullptr; };
  }
  ~SmallGame() { zutl::messages() = messages_before; }
};
}  // namespace

TEST(dedicated_map_text_names_the_next_map_and_its_size) {
  SmallGame game;
  EXPECT((mech3::next_map_lines(0x203) == Lines{"Next map: The Gorge", "XL, recommended for 24"}));
  EXPECT(mech3::next_map_lines(0).empty());      // the server has not told it yet
  EXPECT(mech3::next_map_lines(0x501).empty());  // no such map
}

TEST(dedicated_map_text_says_which_map_is_missing) {
  SmallGame game;
  const std::string missing = "Your game does not have this map.";
  EXPECT((mech3::next_map_lines(0x100) ==
          Lines{"Next map: c1mp1", "Medium, recommended for 8", missing}));
  // The two of patch 1.2 have their names in the files that are missing here.
  EXPECT((mech3::next_map_lines(0x402) ==
          Lines{"Next map: c3mp4", "Large, recommended for 16", missing}));
}
