#include "pack_visuals_selection.h"

#include "content_io.h"

#include <cstdint>
#include <filesystem>

namespace mech3 {
namespace {
namespace fs = std::filesystem;

// The file is bounded to one MiB (content_io::kTextLimit, enforced by read_text)
// and to this many lines; past the bound it counts as unreadable.
constexpr size_t kLineLimit = 65536;

// Strict UTF-8 for one line: no malformed continuation byte, no overlong form,
// no surrogate and nothing past U+10FFFF. Every line is checked before it is
// skipped, so a comment or blank line with invalid bytes is still invalid.
bool utf8_line_valid(const std::string &line) {
    for (size_t i = 0; i < line.size();) {
        const auto lead = static_cast<unsigned char>(line[i]);
        if (lead < 0x80) {
            ++i;
            continue;
        }
        size_t length;
        std::uint32_t point;
        if ((lead & 0xe0) == 0xc0) {
            length = 2;
            point = lead & 0x1f;
        } else if ((lead & 0xf0) == 0xe0) {
            length = 3;
            point = lead & 0x0f;
        } else if ((lead & 0xf8) == 0xf0) {
            length = 4;
            point = lead & 0x07;
        } else {
            return false;  // a continuation byte as lead, or 0xf8 and above
        }
        if (i + length > line.size())
            return false;
        for (size_t j = 1; j < length; ++j) {
            const auto next = static_cast<unsigned char>(line[i + j]);
            if ((next & 0xc0) != 0x80)
                return false;  // malformed continuation
            point = (point << 6) | (next & 0x3f);
        }
        if ((length == 2 && point < 0x80) || (length == 3 && point < 0x800) ||
            (length == 4 && point < 0x10000))
            return false;  // overlong encoding
        if (point >= 0xd800 && point <= 0xdfff)
            return false;  // UTF-16 surrogate
        if (point > 0x10ffff)
            return false;
        i += length;
    }
    return true;
}

ContentProblem line_problem(int line) {
    return {"pack-visuals-line-invalid", "warning",
            "A visuals selection line is not blank, a comment or an exact pack= line.",
            "visuals.txt", line};
}

ContentProblem file_problem() {
    return {"pack-visuals-line-invalid", "warning",
            "The visuals selection file is unreadable, a link, not a regular file or over its "
            "limits.",
            "visuals.txt", 0};
}
} // namespace

PackVisualsSelection read_pack_visuals_selection(const std::string &library) {
    PackVisualsSelection selection;
    if (library.empty())
        return selection;  // no library: the file is not looked for
    fs::path root = fs::u8path(library).lexically_normal();
    while (root.has_relative_path() && root.filename().empty())
        root = root.parent_path();
    if (content_io::is_link(root)) {
        selection.present = true;
        selection.problems.push_back(
            {"mod-unreadable", "error",
             "the pack library cannot be inspected; no pack visuals selected", "", 0});
        return selection;
    }
    const fs::path path = root / "visuals.txt";
    std::error_code status_error;
    const auto status = fs::symlink_status(path, status_error);
    const bool missing = status.type() == fs::file_type::not_found ||
                         status_error == std::errc::no_such_file_or_directory;
    if (missing)
        return selection;
    std::string text;
    std::string why;
    // The shared helper refuses links, non-regular files and files over one MiB.
    if (!content_io::read_text(path, content_io::kTextLimit, &text, &why)) {
        selection.present = true;
        selection.problems.push_back(file_problem());
        return selection;
    }
    selection.present = true;
    // One leading byte order mark. Lines end with LF or CRLF; a final line
    // without LF is accepted, and its CR, if any, stays in the line.
    if (text.compare(0, 3, "\xef\xbb\xbf") == 0)
        text.erase(0, 3);
    size_t start = 0;
    int line_number = 0;
    while (start < text.size()) {
        const size_t eol = text.find('\n', start);
        const bool terminated = eol != std::string::npos;
        const size_t end = terminated ? eol : text.size();
        ++line_number;
        if (line_number > static_cast<int>(kLineLimit)) {
            // Over the line bound: an empty selection with one file-level problem.
            selection.ids.clear();
            selection.first_lines.clear();
            selection.problems.clear();
            selection.problems.push_back(file_problem());
            return selection;
        }
        std::string line = text.substr(start, end - start);
        if (terminated && !line.empty() && line.back() == '\r')
            line.pop_back();  // CR is stripped only from an LF-terminated line
        if (!utf8_line_valid(line))
            selection.problems.push_back(line_problem(line_number));
        else if (line.empty() || line.find_first_not_of(" \t") == std::string::npos ||
                 line[0] == '#')
            ;  // blank (spaces and tabs only) or a comment: skipped
        else if (line.compare(0, 5, "pack=") == 0 &&
                 content_io::pack_id_valid(line.substr(5))) {
            const std::string id = line.substr(5);
            if (selection.first_lines.emplace(id, line_number).second)
                selection.ids.push_back(id);  // the first position and line win
        } else
            selection.problems.push_back(line_problem(line_number));
        if (!terminated)
            break;
        start = eol + 1;
    }
    return selection;
}
} // namespace mech3
