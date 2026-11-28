#pragma once

#include <cstddef>
#include <string>

namespace mech3 {
constexpr size_t kContentRowsPerKind = 1024;
constexpr size_t kContentItemsPerKind = 4096;

// Contract 3, version 1.0: one deterministic JSON document, with a trailing newline.
// Reads only; never initializes SDL, mounts content, migrates ticks or writes.
// Invalid/unreadable library or install arguments throw a plain exception.
std::string content_report(const std::string &install, const std::string &write_dir,
                           const std::string &library, const std::string &runtime_version);

// Returns -1 when this is not a report invocation. Otherwise handles only the
// report's four arguments and returns its process status, before normal startup.
int content_report_command(int argc, char **argv, const std::string &runtime_version);

} // namespace mech3
