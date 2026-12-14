#pragma once

#include <filesystem>
#include <string>

#include "mech3/mods.h"
#include "upgrades/mods/content_io.h"

namespace mech3 {

// One mod folder's mod.txt as the content report reads it. `mod.error` is empty when the
// declaration loads. `problem_code` names a read failure (link, unrepresentable path or
// unreadable text); it stays empty when the text was read and only mod_parse refused it,
// because the report names that fault later as mod-invalid.
struct ModDeclaration {
    ModInfo mod;
    std::string problem_code;
};

// Reads <folder>/mod.txt within content_io::kTextLimit, refusing links, and parses it with
// mod_parse. A pack's text may start with a UTF-8 BOM (only pack mod.txt has a BOM-aware
// reader at startup, so a player mod's is left in). Throws content_io::Limit only when a
// budget is given and runs out; without one it never throws Limit.
ModDeclaration read_mod_declaration(const std::filesystem::path &folder, bool from_pack,
                                    content_io::Budget *budget = nullptr);

// A schema 3 pack's gameplay declaration, <pack_folder>/<gameplay_root>/mod.txt. Every
// folder of gameplay_root under the pack folder is checked for a link or junction first,
// as startup's own pack discovery does (find_pack_mods in mech3/mods.cpp); one is
// refused as mod-unreadable. Then the text is read with read_mod_declaration.
//
// The content report and native startup both call this, so they agree on which packs
// have a gameplay payload that would not load (docs/packs/contracts.md, "HUD selection
// and winners"). The same budget rule as read_mod_declaration applies.
ModDeclaration read_pack_gameplay_declaration(const std::filesystem::path &pack_folder,
                                              const std::string &gameplay_root,
                                              content_io::Budget *budget = nullptr);

// The fault, if any, that keeps a usable schema 3 pack's gameplay payload from loading.
// Empty when the pack has no gameplay root or its mod.txt loads. Callers check
// manifest usability first; this reads nothing for a pack without a gameplay root.
struct PackGameplayFault {
    std::string code;    // a mod-* problem code; empty when the payload loads
    std::string message; // fixed text, never bytes from the file
};
PackGameplayFault pack_gameplay_fault(const std::filesystem::path &pack_folder,
                                      const std::string &gameplay_root);

} // namespace mech3
