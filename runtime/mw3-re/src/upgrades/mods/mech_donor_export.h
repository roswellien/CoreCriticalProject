#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace mech3 {
// Isolated authoring modes. They never initialize SDL, profiles, or gameplay.
// A failed export removes only the new directory it owns; existing output refuses.
std::string export_mech_donor(const std::string& roster,
                             const std::filesystem::path& stock,
                             const std::filesystem::path& output,
                             const std::filesystem::path& runtime);
std::string inventory_mech_source(const std::filesystem::path& source,
                                 const std::vector<std::string>& stocks,
                                 const std::filesystem::path& runtime);
// -1 means this argument vector is not a donor-authoring command.
int donor_command(int argc, char** argv);

namespace mech_donor_export_detail {
void validate_local_path(const std::filesystem::path& path, const char* label);
using WriteFileHook = void (*)(const std::filesystem::path&);
// Scoped test hook invoked right before writing each snapshot file so
// mid-write rollback can be exercised against the real OutputRollback path.
class ScopedWriteHook {
  public:
    explicit ScopedWriteHook(WriteFileHook hook);
    ~ScopedWriteHook();
    ScopedWriteHook(const ScopedWriteHook&) = delete;
    ScopedWriteHook& operator=(const ScopedWriteHook&) = delete;

  private:
    WriteFileHook previous_ = nullptr;
};
} // namespace mech_donor_export_detail
} // namespace mech3
