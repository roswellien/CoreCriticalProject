#pragma once

#include <array>
#include <cstdint>
#include <string>

#include "mech3/mp_stock.h"

// Pure dedicated-server match preflight and offline stock-reader presence check
// (#1151 Phase 2.0a). Independent of network, windows, rendering, audio, global
// game state, and mw3core.
namespace mw3server {

// Typed causes why a dedicated match cannot start. No ready result exists in
// Phase 2.0a because no authoritative simulation driver exists yet.
enum class MatchEligibilityCause : uint8_t {
  kIncompatibleRequirements = 1,
  kMissingInputs = 2,
  kSimulationUnavailable = 3,
};

struct MatchEligibilityInput {
  int32_t map_world_key = mech3::kStockMpMaps[0].world_key;
  uint32_t max_players = mech3::kStockMinPlayers;
  bool requirements_compatible = true;
  bool stock_inputs_present = false;
};

struct MatchEligibilityDecision {
  bool can_start = false;
  MatchEligibilityCause cause = MatchEligibilityCause::kSimulationUnavailable;
};

// Pure match eligibility decision. Always returns can_start == false in Phase 2.0a.
MatchEligibilityDecision evaluate_match_eligibility(const MatchEligibilityInput& input);

// Result of inspecting one fixed stock reader file or its parent directory.
enum class ReaderStatus : uint8_t {
  kPresentUnverified = 0,
  kMissing = 1,
  kAmbiguous = 2,
  kRejectedLink = 3,
  kRejectedSpecial = 4,
  kEmpty = 5,
  kUnreadable = 6,
  kDirectoryLimitExceeded = 7,
};

struct StockMapInspection {
  const char* id = "";
  int32_t world_key = 0;
  ReaderStatus status = ReaderStatus::kMissing;
};

struct ContentInspectionResult {
  bool root_valid = false;
  ReaderStatus root_status = ReaderStatus::kMissing;
  bool complete = false;
  std::array<StockMapInspection, mech3::kStockMpMapCount> maps{};
  MatchEligibilityDecision decision{};
};

// Inspects only the eight fixed zbd/c1..c4/readermp1.zbd and readermp2.zbd
// paths under root_dir without extracting, executing, downloading, traversing
// recursively, following links/reparse points, or writing data.
ContentInspectionResult inspect_stock_content(const std::string& root_dir);

// Whether the files that a round on this map needs are there. The root must be valid.
// Whether the game's folder has the files that every map needs.
bool has_common_game_files(const std::string& root_dir);
bool has_map_files(const std::string& root_dir, const mech3::StockMpMap& map);

// Formats a stable operator report with map IDs, unverified presence status,
// demonstrated mode/rule constraints, and the start refusal. Never includes
// private filesystem paths or archive bytes.
std::string format_content_inspection_report(const ContentInspectionResult& result);

const char* reader_status_text(ReaderStatus status);
const char* eligibility_cause_text(MatchEligibilityCause cause);

}  // namespace mw3server
