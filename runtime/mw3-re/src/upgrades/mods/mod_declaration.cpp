#include "upgrades/mods/mod_declaration.h"

#include <system_error>

namespace mech3 {
namespace fs = std::filesystem;

ModDeclaration read_mod_declaration(const fs::path &folder, bool from_pack,
                                    content_io::Budget *budget) {
    ModDeclaration result;
    ModInfo &mod = result.mod;
    mod.from_pack = from_pack;
    if (content_io::is_link(folder)) {
        mod.error = "The mod folder is a link or junction.";
        result.problem_code = "mod-unreadable";
        return result;
    }
    if (!content_io::utf8(folder, &mod.path) || !content_io::runtime_path_supported(folder)) {
        mod.error = "The runtime cannot represent this content path.";
        result.problem_code = "mod-path-unrepresentable";
        return result;
    }
    try {
        std::string text;
        if (!content_io::read_text(folder / "mod.txt", content_io::kTextLimit, &text, &mod.error,
                                   budget)) {
            result.problem_code = "mod-text-unreadable";
            return result;
        }
        // Match discovery: only pack mod.txt has a BOM-aware reader. Tick and campaign
        // parsing must receive the same bytes as normal startup.
        if (from_pack && text.compare(0, 3, "\xef\xbb\xbf") == 0)
            text.erase(0, 3);
        mod_parse(text, &mod);
    } catch (const std::system_error &) {
        mod.error = "The runtime cannot represent a declaration path.";
        result.problem_code = "mod-path-unrepresentable";
    }
    return result;
}

ModDeclaration read_pack_gameplay_declaration(const fs::path &pack_folder,
                                              const std::string &gameplay_root,
                                              content_io::Budget *budget) {
    // Walk each folder of the root, not just the last: a link at `nested` in
    // `nested/mod` would otherwise send the read outside the pack. The mods library
    // keeps its own walk rather than depend on upgrades/hud.
    fs::path at = pack_folder;
    for (const auto &part : fs::u8path(gameplay_root)) {
        if (budget)
            budget->metadata();
        at /= part;
        if (content_io::is_link(at)) {
            ModDeclaration result;
            result.mod.from_pack = true;
            result.mod.error = "The gameplay root or one of its folders is a link or junction.";
            result.problem_code = "mod-unreadable";
            return result;
        }
    }
    return read_mod_declaration(at, true, budget);
}

PackGameplayFault pack_gameplay_fault(const fs::path &pack_folder,
                                      const std::string &gameplay_root) {
    PackGameplayFault fault;
    if (gameplay_root.empty())
        return fault;
    ModDeclaration declaration;
    try {
        declaration = read_pack_gameplay_declaration(pack_folder, gameplay_root);
    } catch (const std::system_error &) {
        declaration.mod.error = "The runtime cannot represent a declaration path.";
        declaration.problem_code = "mod-path-unrepresentable";
    }
    if (declaration.mod.error.empty())
        return fault;
    // mod_parse's own messages can quote the file's for= value, so a parse refusal gets
    // fixed text here; the reader's other messages are already fixed.
    if (declaration.problem_code.empty()) {
        fault.code = "mod-invalid";
        fault.message = "The gameplay mod.txt has no name= line or is for another game.";
    } else {
        fault.code = declaration.problem_code;
        fault.message = declaration.mod.error;
    }
    return fault;
}

} // namespace mech3
