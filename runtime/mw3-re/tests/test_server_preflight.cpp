#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "check.h"
#include "mech3/mp_stock.h"
#include "server/preflight.h"

namespace {

std::filesystem::path make_scratch_dir(const char* suffix) {
  const std::filesystem::path dir = std::filesystem::path(MW3_TEST_TMP) / suffix;
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::filesystem::create_directories(dir, ec);
  return dir;
}

void write_bytes(const std::filesystem::path& path, const std::string& content) {
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
}

void populate_complete_tree(const std::filesystem::path& root, bool mixed_case,
                            const std::string& payload) {
  const char* zbd_dir = mixed_case ? "ZBD" : "zbd";
  for (size_t i = 0; i < mech3::kStockMpMapCount; ++i) {
    const mech3::StockMpMap& entry = mech3::kStockMpMaps[i];
    std::string folder = entry.folder;
    std::string file = entry.reader_file;
    if (mixed_case) folder[0] = 'C';
    if (mixed_case && (i % 2 == 0)) {
      file[0] = 'R';
      file[6] = 'M';
      file[7] = 'P';
    }
    write_bytes(root / zbd_dir / folder / file, payload);
  }
}

}  // namespace

TEST(server_preflight_stock_map_keys_and_messages) {
  constexpr std::array<int32_t, 8> kExpectedKeys = {
      0x100, 0x200, 0x101, 0x201, 0x102, 0x202, 0x103, 0x203,
  };
  constexpr std::array<int32_t, 8> kExpectedMessages = {
      0x320, 0x321, 0x322, 0x323, 0x324, 0x325, 0x326, 0x327,
  };
  constexpr std::array<const char*, 8> kExpectedIds = {
      "c1mp1", "c1mp2", "c2mp1", "c2mp2", "c3mp1", "c3mp2", "c4mp1", "c4mp2",
  };

  EXPECT(mech3::kStockMpMaps.size() == 8);
  for (size_t i = 0; i < mech3::kStockMpMaps.size(); ++i) {
    const mech3::StockMpMap& entry = mech3::kStockMpMaps[i];
    EXPECT(entry.world_key == kExpectedKeys[i]);
    EXPECT(entry.message_id == kExpectedMessages[i]);
    EXPECT(std::strcmp(entry.id, kExpectedIds[i]) == 0);
    EXPECT(entry.world_key == ((entry.map_number << 8) | entry.folder_index));
    const mech3::StockMpMap* found = mech3::find_stock_mp_map(entry.world_key);
    EXPECT(found != nullptr && found->world_key == entry.world_key &&
           found->message_id == entry.message_id);
  }

  for (int32_t invalid_key : {0, -1, 0x000, 0x004, 0x104, 0x204, 0x300, 0x301}) {
    EXPECT(mech3::find_stock_mp_map(invalid_key) == nullptr);
  }
}

TEST(server_preflight_match_eligibility_causes) {
  using mw3server::MatchEligibilityCause;
  using mw3server::MatchEligibilityDecision;
  using mw3server::MatchEligibilityInput;

  // Invalid map key -> incompatible requirements.
  {
    MatchEligibilityInput input;
    input.map_world_key = 0x300;
    input.max_players = 4;
    input.requirements_compatible = true;
    input.stock_inputs_present = true;
    const MatchEligibilityDecision decision = mw3server::evaluate_match_eligibility(input);
    EXPECT(!decision.can_start && decision.cause == MatchEligibilityCause::kIncompatibleRequirements);
  }

  // Invalid player count -> incompatible requirements.
  for (uint32_t bad_players : {0u, 1u, 9u}) {
    MatchEligibilityInput input;
    input.map_world_key = 0x100;
    input.max_players = bad_players;
    input.requirements_compatible = true;
    input.stock_inputs_present = true;
    const MatchEligibilityDecision decision = mw3server::evaluate_match_eligibility(input);
    EXPECT(!decision.can_start && decision.cause == MatchEligibilityCause::kIncompatibleRequirements);
  }

  // Incompatible requirements flag -> incompatible requirements.
  {
    MatchEligibilityInput input;
    input.map_world_key = 0x203;
    input.max_players = 8;
    input.requirements_compatible = false;
    input.stock_inputs_present = true;
    const MatchEligibilityDecision decision = mw3server::evaluate_match_eligibility(input);
    EXPECT(!decision.can_start && decision.cause == MatchEligibilityCause::kIncompatibleRequirements);
  }

  // Valid key and requirements, missing inputs -> missing inputs.
  {
    MatchEligibilityInput input;
    input.map_world_key = 0x101;
    input.max_players = 4;
    input.requirements_compatible = true;
    input.stock_inputs_present = false;
    const MatchEligibilityDecision decision = mw3server::evaluate_match_eligibility(input);
    EXPECT(!decision.can_start && decision.cause == MatchEligibilityCause::kMissingInputs);
  }

  // All inputs present -> still cannot start in Phase 2.0a (simulation unavailable).
  for (const mech3::StockMpMap& entry : mech3::kStockMpMaps) {
    MatchEligibilityInput input;
    input.map_world_key = entry.world_key;
    input.max_players = 8;
    input.requirements_compatible = true;
    input.stock_inputs_present = true;
    const MatchEligibilityDecision decision = mw3server::evaluate_match_eligibility(input);
    EXPECT(!decision.can_start && decision.cause == MatchEligibilityCause::kSimulationUnavailable);
  }
}

TEST(server_preflight_offline_inspection_synthetic_tree) {
  using mw3server::ContentInspectionResult;
  using mw3server::MatchEligibilityCause;
  using mw3server::ReaderStatus;

  const std::string junk = "NON_ARCHIVE_JUNK_MARKER_98765";

  // 1. Complete mixed-case synthetic tree with junk bytes: present (unverified), no leaks, no mutations.
  {
    const std::filesystem::path root = make_scratch_dir("preflight_complete");
    populate_complete_tree(root, true, junk);

    const ContentInspectionResult res = mw3server::inspect_stock_content(root.u8string());
    EXPECT(res.root_valid && res.complete);
    EXPECT(!res.decision.can_start &&
           res.decision.cause == MatchEligibilityCause::kSimulationUnavailable);
    for (const mw3server::StockMapInspection& map : res.maps) {
      EXPECT(map.status == ReaderStatus::kPresentUnverified);
    }

    const std::string report = mw3server::format_content_inspection_report(res);
    EXPECT(report.find("unverified") != std::string::npos);
    EXPECT(report.find("simulation unavailable") != std::string::npos);
    EXPECT(report.find("Constraints:") != std::string::npos);
    EXPECT(report.find(root.u8string()) == std::string::npos);
    EXPECT(report.find(junk) == std::string::npos);
    for (const mech3::StockMpMap& entry : mech3::kStockMpMaps) {
      EXPECT(report.find(entry.id) != std::string::npos);
    }

    // Verify no files were mutated.
    std::ifstream check_file(root / "ZBD" / "C1" / "ReaderMP1.zbd", std::ios::binary);
    std::string read_back((std::istreambuf_iterator<char>(check_file)),
                          std::istreambuf_iterator<char>());
    EXPECT(read_back == junk);
  }

  // 2. Partial tree (missing c4mp2): incomplete with missing inputs.
  {
    const std::filesystem::path root = make_scratch_dir("preflight_partial");
    populate_complete_tree(root, false, junk);
    std::error_code ec;
    std::filesystem::remove(root / "zbd" / "c4" / "readermp2.zbd", ec);

    const ContentInspectionResult res = mw3server::inspect_stock_content(root.u8string());
    EXPECT(res.root_valid && !res.complete);
    EXPECT(res.maps[7].status == ReaderStatus::kMissing);
    for (size_t i = 0; i < 7; ++i) {
      EXPECT(res.maps[i].status == ReaderStatus::kPresentUnverified);
    }
    EXPECT(!res.decision.can_start && res.decision.cause == MatchEligibilityCause::kMissingInputs);
  }

  // 3. Empty (0-byte) reader file rejected as kEmpty.
  {
    const std::filesystem::path root = make_scratch_dir("preflight_empty");
    populate_complete_tree(root, false, junk);
    write_bytes(root / "zbd" / "c2" / "readermp1.zbd", "");

    const ContentInspectionResult res = mw3server::inspect_stock_content(root.u8string());
    EXPECT(res.root_valid && !res.complete);
    EXPECT(res.maps[2].status == ReaderStatus::kEmpty);
    EXPECT(res.decision.cause == MatchEligibilityCause::kMissingInputs);
  }

  // 4. Directory where a reader file is expected rejected as kRejectedSpecial.
  {
    const std::filesystem::path root = make_scratch_dir("preflight_dir_as_file");
    populate_complete_tree(root, false, junk);
    std::error_code ec;
    const std::filesystem::path target = root / "zbd" / "c3" / "readermp1.zbd";
    std::filesystem::remove(target, ec);
    std::filesystem::create_directory(target, ec);

    const ContentInspectionResult res = mw3server::inspect_stock_content(root.u8string());
    EXPECT(res.root_valid && !res.complete);
    EXPECT(res.maps[4].status == ReaderStatus::kRejectedSpecial);
  }

  // 5. Regular file where zbd directory is expected rejected as kRejectedSpecial.
  {
    const std::filesystem::path root = make_scratch_dir("preflight_file_as_zbd");
    write_bytes(root / "zbd", junk);

    const ContentInspectionResult res = mw3server::inspect_stock_content(root.u8string());
    EXPECT(res.root_valid && !res.complete);
    for (const mw3server::StockMapInspection& map : res.maps) {
      EXPECT(map.status == ReaderStatus::kRejectedSpecial);
    }
  }

  // 6. Symlink rejection (when OS permits creating symlinks).
  {
    const std::filesystem::path root = make_scratch_dir("preflight_symlink");
    populate_complete_tree(root, false, junk);
    const std::filesystem::path outside = make_scratch_dir("preflight_symlink_target") / "real.zbd";
    write_bytes(outside, junk);

    std::error_code ec;
    const std::filesystem::path link_path = root / "zbd" / "c1" / "readermp2.zbd";
    std::filesystem::remove(link_path, ec);
    std::filesystem::create_symlink(outside, link_path, ec);
    if (!ec) {
      const ContentInspectionResult res = mw3server::inspect_stock_content(root.u8string());
      EXPECT(res.root_valid && !res.complete);
      EXPECT(res.maps[1].status == ReaderStatus::kRejectedLink);
    }
  }

  // 7. Ambiguous case-variant match on case-sensitive filesystems.
  {
    const std::filesystem::path root = make_scratch_dir("preflight_ambiguous");
    populate_complete_tree(root, false, junk);
    write_bytes(root / "zbd" / "c1" / "ReaderMP1.zbd", junk);

    size_t c1_entries = 0;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(root / "zbd" / "c1", ec)) {
      (void)entry;
      ++c1_entries;
    }
    if (c1_entries == 3) {
      const ContentInspectionResult res = mw3server::inspect_stock_content(root.u8string());
      EXPECT(res.root_valid && !res.complete);
      EXPECT(res.maps[0].status == ReaderStatus::kAmbiguous);
    }
  }

  // 8. Nonexistent and empty roots.
  {
    const ContentInspectionResult empty_res = mw3server::inspect_stock_content("");
    EXPECT(!empty_res.root_valid && !empty_res.complete);
    EXPECT(empty_res.decision.cause == MatchEligibilityCause::kMissingInputs);

    const std::filesystem::path missing =
        std::filesystem::path(MW3_TEST_TMP) / "preflight_does_not_exist";
    const ContentInspectionResult missing_res = mw3server::inspect_stock_content(missing.u8string());
    EXPECT(!missing_res.root_valid && !missing_res.complete);
    EXPECT(missing_res.root_status == ReaderStatus::kMissing);
  }
}

TEST(server_preflight_mounted_install_offline_inspection) {
  const std::filesystem::path game_dir = std::filesystem::u8path(MW3_GAME_DIR);
  std::error_code ec;
  if (!std::filesystem::is_directory(game_dir, ec)) return;

  const mw3server::ContentInspectionResult res = mw3server::inspect_stock_content(MW3_GAME_DIR);
  EXPECT(res.root_valid && res.complete);
  EXPECT(!res.decision.can_start &&
         res.decision.cause == mw3server::MatchEligibilityCause::kSimulationUnavailable);
  for (const mw3server::StockMapInspection& map : res.maps) {
    EXPECT(map.status == mw3server::ReaderStatus::kPresentUnverified);
  }
  const std::string report = mw3server::format_content_inspection_report(res);
  EXPECT(report.find(MW3_GAME_DIR) == std::string::npos);
  EXPECT(report.find("complete (unverified)") != std::string::npos);
}

TEST(server_preflight_a_map_needs_all_its_files) {
  const std::filesystem::path root = make_scratch_dir("preflight_map_files");
  const mech3::StockMpMap& map = mech3::kStockMpMaps[1];  // c1mp2
  const std::filesystem::path folder = root / "zbd" / "C1";
  const std::vector<std::string> files = {"gamez.zbd", "ANIM.zbd", "reader.zbd", "ReaderMP2.zbd"};
  for (const std::string& file : files) write_bytes(folder / file, "x");
  EXPECT(mw3server::has_map_files(root.u8string(), map));
  EXPECT(!mw3server::has_map_files(root.u8string(), mech3::kStockMpMaps[0]));
  EXPECT(!mw3server::has_map_files(root.u8string(), mech3::kStockMpMaps[2]));
  for (const std::string& file : files) {
    std::filesystem::remove(folder / file);
    EXPECT(!mw3server::has_map_files(root.u8string(), map));
    write_bytes(folder / file, "x");
  }
}
