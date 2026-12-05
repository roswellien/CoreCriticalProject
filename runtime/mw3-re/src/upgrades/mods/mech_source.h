#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace mech3 {
// Isolated authoring-tool entry, before SDL/profile initialization. No writes,
// inferred install, donor export, or runtime relaxation of ordinary readers.
std::string check_mech_source(const std::filesystem::path &source,
                              const std::vector<std::string> &stock_roots,
                              std::vector<std::string> *notes);
} // namespace mech3
