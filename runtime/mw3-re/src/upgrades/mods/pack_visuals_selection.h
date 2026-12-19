#pragma once

#include "pack_manifest.h"

namespace mech3 {

// Contract 2's visuals.txt in the pack library: which packs' visuals are on, in
// file order, first listed wins. present is false only when there is no library
// or the file is absent; an empty or unreadable file is present with no ids.
struct PackVisualsSelection {
    bool present = false;
    std::vector<std::string> ids;
    std::map<std::string, int> first_lines;
    std::vector<ContentProblem> problems;
};

// Reads <library>/visuals.txt once, bounded to one MiB and 65536 lines, refusing
// links and non-regular files. Problem messages are fixed text with a line
// number: never a machine path or bytes from the file.
PackVisualsSelection read_pack_visuals_selection(const std::string &library);

} // namespace mech3
