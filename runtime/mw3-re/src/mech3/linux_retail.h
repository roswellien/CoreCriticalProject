#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "rekit/installshield.h"

namespace mech3::linux_retail {

// Preview-only admission, using the Windows launcher's canonical media pins.
bool verify_base(const std::vector<uint8_t> &header, uint64_t bytes, const rekit::CabRead &read,
                 const std::function<bool()> &keep_going, std::string *error);
bool verify_patch_package(const std::filesystem::path &package, std::string *error);
bool apply_patch(const std::filesystem::path &package, const std::filesystem::path &staged_install,
                 std::string *error);
bool verify_install(const std::filesystem::path &install, std::string *error,
                    const std::function<bool()> &keep_going = {});

} // namespace mech3::linux_retail
