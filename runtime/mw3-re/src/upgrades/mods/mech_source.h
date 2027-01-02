#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace mech3 {
// Isolated authoring-tool entry, before SDL/profile initialization. No writes,
// inferred install or runtime relaxation of ordinary readers. Donor authoring
// entry points live in mech_donor_export.h and reuse this checker's collector.
std::string check_mech_source(const std::filesystem::path &source,
                              const std::vector<std::string> &stock_roots,
                              std::vector<std::string> *notes);
namespace mech_source_detail {
struct StockWeaponFixture {
    std::vector<std::string> absent_services;
    std::vector<std::string> world_nodes;
    std::vector<std::string> animation_names;
};

// Runs the native weapon closure in isolation with authored stock fixtures.
void check_stock_weapon_closure(const std::vector<std::string> &stock_roots,
                                const std::vector<std::string> &services,
                                const std::vector<std::string> &fitted,
                                const StockWeaponFixture &fixture = {});
} // namespace mech_source_detail
} // namespace mech3
