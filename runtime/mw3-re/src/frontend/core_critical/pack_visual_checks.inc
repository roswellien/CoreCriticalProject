// Asset-free schema 3 registration checks beside the prepared draw checks.
#include "../../../third_party/nlohmann-json/json.hpp"
#include "platform/prepared_pack_visuals.h"
#include "upgrades/mods/pack_visuals_selection.h"
#include "platform/sha256.hpp"
#include "frontend/sdl/log_lines.h"
#if defined(_WIN32)
#include <io.h>

// Junctions exercise Windows reparse protection without administrator or
// Developer Mode privileges. Both ends belong to this fixture's temporary tree.
static void make_visual_test_junction(const std::filesystem::path &link,
                                      const std::filesystem::path &target) {
    const auto substitute = L"\\??\\" + target.native();
    const auto display = target.native();
    struct Header {
        DWORD tag;
        WORD length, reserved, substitute_offset, substitute_length, display_offset, display_length;
    };
    const auto path_bytes = (substitute.size() + display.size() + 2) * sizeof(wchar_t);
    std::vector<char> bytes(sizeof(Header) + path_bytes, 0);
    Header header{IO_REPARSE_TAG_MOUNT_POINT,
                  static_cast<WORD>(8 + path_bytes),
                  0,
                  0,
                  static_cast<WORD>(substitute.size() * sizeof(wchar_t)),
                  static_cast<WORD>((substitute.size() + 1) * sizeof(wchar_t)),
                  static_cast<WORD>(display.size() * sizeof(wchar_t))};
    std::memcpy(bytes.data(), &header, sizeof header);
    std::memcpy(bytes.data() + sizeof header, substitute.data(), header.substitute_length);
    std::memcpy(bytes.data() + sizeof header + header.display_offset, display.data(),
                header.display_length);
    std::filesystem::create_directory(link);
    const auto handle =
        CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    require(handle != INVALID_HANDLE_VALUE, "Cannot open fixture junction");
    DWORD returned = 0;
    const bool created =
        DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, bytes.data(),
                        static_cast<DWORD>(bytes.size()), nullptr, 0, &returned, nullptr);
    CloseHandle(handle);
    require(created, "Cannot create fixture junction");
}

// A non-Microsoft GUID reparse point is legal on a regular NTFS file without
// symlink privilege. It exercises the same mandatory refusal of file reparse
// points; no unsupported symlink attempt can become a missing-file test.
static void make_visual_test_file_reparse(const std::filesystem::path &file) {
    struct Buffer {
        DWORD tag = 0x42;
        WORD length = 0, reserved = 0;
        GUID identity{0x3823fb63, 0xe206, 0x4d78, {0xb4, 0x60, 0x27, 0x4f, 0x01, 0x57, 0x66, 0x82}};
    } buffer;
    const auto handle = CreateFileW(file.c_str(), GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    require(handle != INVALID_HANDLE_VALUE, "Cannot open file-reparse fixture");
    DWORD returned = 0;
    const auto created = DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, &buffer,
        sizeof buffer, nullptr, 0, &returned, nullptr);
    CloseHandle(handle);
    const auto attributes = GetFileAttributesW(file.c_str());
    require(created && attributes != INVALID_FILE_ATTRIBUTES &&
                (attributes & FILE_ATTRIBUTE_REPARSE_POINT) && !(attributes & FILE_ATTRIBUTE_DIRECTORY),
            "Cannot create required regular-file reparse fixture");
}
#endif

template <typename Action> static std::string capture_visual_stream(std::FILE *stream, Action action) {
    auto *output = std::tmpfile();
    require(output != nullptr, "Cannot create stderr capture");
#if defined(_WIN32)
    const auto descriptor = ::_fileno(stream);
    const auto saved = ::_dup(descriptor);
    const auto capture = ::_fileno(output);
    const auto redirect = [&](int from) { return ::_dup2(from, descriptor); };
    const auto close_saved = [&] { ::_close(saved); };
#else
    const auto descriptor = ::fileno(stream);
    const auto saved = ::dup(descriptor);
    const auto capture = ::fileno(output);
    const auto redirect = [&](int from) { return ::dup2(from, descriptor); };
    const auto close_saved = [&] { ::close(saved); };
#endif
    require(saved >= 0, "Cannot save stderr");
    std::fflush(stream);
    require(redirect(capture) >= 0, "Cannot redirect stderr");
    try {
        action();
    } catch (...) {
        std::fflush(stream);
        redirect(saved);
        close_saved();
        std::fclose(output);
        throw;
    }
    std::fflush(stream);
    redirect(saved);
    close_saved();
    std::rewind(output);
    std::string result;
    char buffer[4096];
    while (const auto count = std::fread(buffer, 1, sizeof buffer, output)) result.append(buffer, count);
    std::fclose(output);
    return result;
}

template <typename Action> static std::string capture_visual_stderr(Action action) {
    return capture_visual_stream(stderr, action);
}

// Simulate an open RunLog without threads or files, then exercise its real
// stamper. Raw stderr alone would miss a warning accidentally stamped as info.
struct VisualLogMarkers {
    decltype(sdlfe::log::g_drain.load()) previous = sdlfe::log::g_drain.load();
    VisualLogMarkers() { sdlfe::log::g_drain = +[](unsigned, bool) {}; }
    ~VisualLogMarkers() { sdlfe::log::g_drain = previous; }
};

template <typename Action> static std::string capture_visual_warning(Action action) {
    VisualLogMarkers markers;
    const auto raw = capture_visual_stderr(action);
    require(raw.rfind(std::string{sdlfe::log::kMarker, 'W'}, 0) == 0,
            "Pack warning lacks merged develop's warning marker");
    sdlfe::LogOutput output;
    sdlfe::LineStamper('I').feed(raw.data(), raw.size(), 1.0, output);
    require(!output.problems.empty() && output.log == output.problems,
            "Pack warning did not reach the problems log at warning level");
    return output.console;
}

namespace fs = std::filesystem;

namespace {

// Writes exact bytes (binary, NUL-safe) so fixtures keep their precise layout.
void write_visual_selection_bytes(const fs::path& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    require(out.is_open(), "pvs: open fixture file for writing");
    if (!bytes.empty()) {
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    out.flush();
    require(out.good(), "pvs: write fixture bytes");
}

// The single shared reader lookup, keyed by the library path.
mech3::PackVisualsSelection read_visual_selection(const fs::path& library) {
    return mech3::read_pack_visuals_selection(library.string());
}

// One expected reader issue: fixed file name, expected line, non-empty code,
// expected severity, and no absolute temp-root leak in the message.
void require_visual_selection_problem(const mech3::PackVisualsSelection& selection, int line,
                             const fs::path& root,
                             const char* what) {
    require(selection.problems.size() == 1, what);
    const mech3::ContentProblem& problem = selection.problems.front();
    require(problem.line == line, what);
    require(problem.file == "visuals.txt", what);
    require(problem.code == "pack-visuals-line-invalid", what);
    require(problem.severity == "warning" && !problem.message.empty(), what);
    require(problem.message.find(root.string()) == std::string::npos, what);
    require(problem.message.find(root.generic_string()) == std::string::npos, what);
}

// Fresh owned temp root per check; cleanup is error_code-only so the
// destructor can never throw while unwinding.
struct VisualSelectionDirectory {
    fs::path root;

    VisualSelectionDirectory() {
        const long long stamp = static_cast<long long>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        root = fs::temp_directory_path() /
               ("cc_pvs_selection_" + std::to_string(stamp) + "_" +
                std::to_string(reinterpret_cast<unsigned long long>(this)));
        std::error_code ec;
        fs::create_directories(root, ec);
        require(!ec, "pvs: create temp root");
    }
    ~VisualSelectionDirectory() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    VisualSelectionDirectory(const VisualSelectionDirectory&) = delete;
    VisualSelectionDirectory& operator=(const VisualSelectionDirectory&) = delete;
};

void remove_visual_selection_file(const fs::path& visuals) {
    std::error_code ec;
    fs::remove(visuals, ec);  // also clears an empty directory fixture
    require(!ec, "pvs: remove visuals.txt fixture");
}

}  // namespace

// Same call shape as register_pack_visuals so existing call sites can be
// renamed mechanically.  Each call rewrites library/visuals.txt from `ids`,
// runs the shared reader exactly once, appends any reader problems to `log`
// code-first with their line, and forwards the reader's id selection to the
// prepared registration.  An empty library skips the write/read entirely and
// registers with empty ids so a stale catalogue from an earlier call clears.
template <typename AssetsT>
void register_selected_pack_visuals(const std::string& library,
                                    const std::vector<std::string>& ids,
                                    const std::vector<std::string>& mounts,
                                    AssetsT& assets,
                                    std::vector<std::string>& log,
                                    bool supported = true) {
    if (library.empty()) {
        platform::prepared::register_pack_visuals(
            library, std::vector<std::string>{}, mounts, assets, log, supported);
        return;
    }
    const fs::path library_path(library);
    {
        std::error_code ec;
        fs::create_directories(library_path, ec);  // best effort; write reports real failures
    }
    std::string bytes;
    for (const std::string& id : ids) {
        bytes += "pack=";
        bytes += id;
        bytes += '\n';
    }
    const fs::path visuals = library_path / "visuals.txt";
    std::ofstream out(visuals, std::ios::binary | std::ios::trunc);
    require(out.is_open(), "register_selected_pack_visuals: open visuals.txt");
    if (!bytes.empty()) {
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    out.flush();
    require(out.good(), "register_selected_pack_visuals: write visuals.txt");
    out.close();

    const mech3::PackVisualsSelection selection =
        mech3::read_pack_visuals_selection(library);
    for (const mech3::ContentProblem& problem : selection.problems) {
        std::string where = problem.file;
        if (problem.line > 0)
            where += ":" + std::to_string(problem.line);
        log.push_back(problem.code + ": Pack visuals: " + problem.message +
                      (where.empty() ? std::string() : " (" + where + ")"));
    }
    platform::prepared::register_pack_visuals(library, selection.ids, mounts,
                                              assets, log, supported, selection.first_lines);
}

// Table-driven regression for the visuals.txt reader contract, intended to be
// called from the start of contract_regression.  Uses its own temp root (not
// the authored pack fixture of check_pack_visuals) so every case starts from
// a clean library directory; each fixture is removed before the next case.
void check_pack_visuals_selection_file() {
    VisualSelectionDirectory temporary;
    std::error_code ec;
    const fs::path library = temporary.root / "library";
    fs::create_directories(library, ec);
    require(!ec, "pvs: create library dir");
    const fs::path visuals = library / "visuals.txt";

    for (const std::string bytes : {std::string("\xef\xbb\xbf"),
                                   std::string("#\xc3\xa9 \xe2\x82\xac \xf0\x9f\x98\x80\n")}) {
        write_visual_selection_bytes(visuals, bytes);
        const auto selection = read_visual_selection(library);
        require(selection.present && selection.ids.empty() && selection.first_lines.empty() &&
                    selection.problems.empty(),
                "BOM-only file or valid multi-byte UTF-8 comment was not skipped cleanly");
        remove_visual_selection_file(visuals);
    }

    const auto linked_library = temporary.root / "linked-library";
#if defined(_WIN32)
    make_visual_test_junction(linked_library, library);
#else
    fs::create_directory_symlink(library, linked_library);
#endif
    std::vector<std::string> suffixes = {"", "/", "/."};
#if defined(_WIN32)
    suffixes.push_back("\\");
#endif
    const std::string library_message =
        "the pack library cannot be inspected; no pack visuals selected";
    const std::string library_log = "mod-unreadable: Pack visuals: " + library_message;
    for (const std::string bytes : {"pack=unvisited\n", "pack=Bad Id\n", ""}) {
        if (!bytes.empty())
            write_visual_selection_bytes(visuals, bytes);
        for (const auto &suffix : suffixes) {
            const auto library_arg = linked_library.string() + suffix;
            const auto selection = read_visual_selection(library_arg);
            require(selection.present && selection.ids.empty() && selection.first_lines.empty(),
                    "Reader followed a linked library root");
            require(selection.problems.size() == 1,
                    "Linked library must produce exactly one problem");
            const auto &problem = selection.problems.front();
            require(problem.code == "mod-unreadable" && problem.severity == "error" &&
                        problem.file.empty() && problem.line == 0 &&
                        problem.message == library_message,
                    "Linked library was blamed on visuals.txt or changed its fixed diagnostic");
            std::vector<std::string> messages;
            const auto bindings = platform::prepared::select_pack_visuals(
                library_arg, {"unvisited"}, {}, messages);
            require(bindings.empty() && messages == std::vector<std::string>{library_log},
                    "Start scan followed a linked library or changed its fixed diagnostic");
            // Exercise the real start's reader/log/registration order too: empty
            // ids must neither duplicate the root problem nor blame visuals.txt.
            messages.clear();
            for (const auto &entry : selection.problems) {
                std::string where = entry.file;
                if (entry.line > 0)
                    where += ":" + std::to_string(entry.line);
                messages.push_back(entry.code + ": Pack visuals: " + entry.message +
                                   (where.empty() ? "" : " (" + where + ")"));
            }
            sdlfe::CoreCriticalAssets assets;
            platform::prepared::register_pack_visuals(
                library_arg, selection.ids, {}, assets, messages, true, selection.first_lines);
            require(assets.empty() && messages == std::vector<std::string>{library_log},
                    "Start must log the linked library once, without a file problem");
        }
        if (!bytes.empty())
            remove_visual_selection_file(visuals);
    }
    fs::remove(linked_library);

    // -- missing vs empty are distinct outcomes ------------------------------
    {
        mech3::PackVisualsSelection selection = read_visual_selection(library);
        require(!selection.present, "pvs: missing visuals.txt => not present");
        require(selection.ids.empty() && selection.first_lines.empty() && selection.problems.empty(),
                "pvs: missing => zero issues");
        write_visual_selection_bytes(visuals, "");
        selection = read_visual_selection(library);
        require(selection.present, "pvs: empty file => present");
        require(selection.ids.empty() && selection.first_lines.empty() && selection.problems.empty(),
                "pvs: empty file => zero ids, zero issues");
        remove_visual_selection_file(visuals);
    }

    // -- BOM + comment + blank + CRLF/LF mix + dedupe, no final LF -----------
    {
        const std::string content =
            "\xEF\xBB\xBF" "#comment\r\n"
            "  \t \r\n"
            "pack=second\r\n"
            "pack=first\n"
            "pack=second";  // last row has no final LF and dedupes onto line 3
        write_visual_selection_bytes(visuals, content);
        const mech3::PackVisualsSelection selection = read_visual_selection(library);
        require(selection.present && selection.problems.empty(), "pvs: combined content is clean");
        require(selection.ids.size() == 2 && selection.ids[0] == "second" && selection.ids[1] == "first",
                "pvs: dedupe keeps first order");
        require(selection.first_lines.size() == 2, "pvs: two first_lines entries");
        require(selection.first_lines.at("second") == 3 && selection.first_lines.at("first") == 4,
                "pvs: first lines are 3 and 4");
        remove_visual_selection_file(visuals);
    }

    // -- valid id shapes: numeric, 40 chars (incl _ and -), LF-only, no LF ---
    {
        const std::string id40 = "9" + std::string(38, '_') + "-";  // exactly 40 chars
        write_visual_selection_bytes(visuals, "pack=123\npack=" + id40);  // LF only, no final LF
        mech3::PackVisualsSelection selection = read_visual_selection(library);
        require(selection.present && selection.problems.empty(), "pvs: numeric + 40-char ids clean");
        require(selection.ids.size() == 2 && selection.ids[0] == "123" && selection.ids[1] == id40,
                "pvs: numeric and 40-char ids returned");
        require(selection.first_lines.at("123") == 1 && selection.first_lines.at(id40) == 2,
                "pvs: lines 1 and 2");
        remove_visual_selection_file(visuals);

        write_visual_selection_bytes(visuals, "pack=alpha\npack=beta\n");  // LF only, final LF
        selection = read_visual_selection(library);
        require(selection.present && selection.problems.empty(), "pvs: LF-only file clean");
        require(selection.ids.size() == 2 && selection.ids[0] == "alpha" && selection.ids[1] == "beta",
                "pvs: LF-only ids");
        require(selection.first_lines.at("alpha") == 1 && selection.first_lines.at("beta") == 2,
                "pvs: LF-only lines");
        remove_visual_selection_file(visuals);
    }

    // -- only one BOM is stripped, even at file start ------------------------
    {
        write_visual_selection_bytes(visuals, std::string("\xEF\xBB\xBF\xEF\xBB\xBF" "pack=ok"));
        const mech3::PackVisualsSelection selection = read_visual_selection(library);
        require(selection.present, "pvs: double BOM at start => present");
        require_visual_selection_problem(selection, 1, temporary.root, "pvs: double BOM at start");
        require(selection.ids.empty(), "pvs: second BOM leaves row malformed");
        remove_visual_selection_file(visuals);
    }

    // -- malformed rows: one warning at line 3, valid line 4 survives --------
    {
        struct Row {
            const char* name;
            std::string bytes;
        };
        const std::string prefix = "#prefix\n\n";   // line 1 comment, line 2 blank
        const std::string suffix = "\npack=after";  // line 4 valid, no final LF
        const std::vector<Row> rows = {
            {"leading whitespace", " pack=abc"},
            {"indented #", "  # not a comment"},
            {"wrong key", "pak=abc"},
            {"space before =", "pack =abc"},
            {"space after =", "pack= abc"},
            {"empty id", "pack="},
            {"uppercase key", "PACK=abc"},
            {"uppercase id", "pack=ABC"},
            {"embedded space", "pack=ab cd"},
            {"trailing space", "pack=abc "},
            {"trailing tab", "pack=abc\t"},
            {"extra token", "pack=abc x=y"},
            {"initial underscore", "pack=_abc"},
            {"initial dash", "pack=-abc"},
            {"41-char id", "pack=" + std::string(41, 'a')},
            {"non-ASCII id", "pack=ab\xC3\xA9"},
            {"lone CR mid-line", "pack=a\rb"},
            {"lone CR before space", "pack=abc\r "},
            {"missing pack= prefix", "abc"},
            {"BOM mid-file", std::string("\xEF\xBB\xBF" "pack=ok")},
            {"double BOM not at start", std::string("\xEF\xBB\xBF\xEF\xBB\xBF" "pack=ok")},
            {"embedded NUL", std::string("pack=a\0b", 8)},  // raw bytes must survive
            {"UTF-8 lone continuation", "pack=a\x80"},
            {"UTF-8 overlong", "pack=\xC0\x80"},
            {"UTF-8 truncated", "pack=a\xC3"},
            {"UTF-8 surrogate", "pack=\xED\xA0\x80"},
            {"UTF-8 beyond U+10FFFF", "pack=\xF4\x90\x80\x80"},
            {"malformed UTF-8 in comment", "#\x80 comment"},
        };
        for (const Row& row : rows) {
            write_visual_selection_bytes(visuals, prefix + row.bytes + suffix);
            const mech3::PackVisualsSelection selection = read_visual_selection(library);
            require(selection.present, row.name);
            require_visual_selection_problem(selection, 3, temporary.root, row.name);
            require(selection.ids.size() == 1 && selection.ids[0] == "after", row.name);
            require(selection.first_lines.size() == 1 && selection.first_lines.at("after") == 4,
                    row.name);
            remove_visual_selection_file(visuals);
        }
    }

    write_visual_selection_bytes(visuals, "pack=terminal\r");
    const auto terminal_cr = read_visual_selection(library);
    require_visual_selection_problem(terminal_cr, 1, temporary.root, "Terminal CR was trimmed");
    require(terminal_cr.ids.empty(), "Terminal CR enabled a pack");
    remove_visual_selection_file(visuals);
    const auto no_library = mech3::read_pack_visuals_selection("");
    require(!no_library.present && no_library.problems.empty() && no_library.ids.empty(),
            "No library performed selection");

    // -- line and byte limits --------------------------------------------------
    {
        write_visual_selection_bytes(visuals, std::string(65536, '\n'));
        mech3::PackVisualsSelection selection = read_visual_selection(library);
        require(selection.present && selection.problems.empty() && selection.ids.empty(),
                "pvs: 65536 blank LF lines accepted");
        remove_visual_selection_file(visuals);

        write_visual_selection_bytes(visuals, "pack=kept\n" + std::string(65536, '\n'));  // 65537 lines
        selection = read_visual_selection(library);
        require(selection.present, "pvs: over line limit => present");
        require_visual_selection_problem(selection, 0, temporary.root, "pvs: 65537 lines");
        require(selection.ids.empty() && selection.first_lines.empty(),
                "pvs: line-limit failure clears all ids/first_lines");
        remove_visual_selection_file(visuals);

        std::string exact = "pack=ab\n#";  // pad with a comment to exactly 1 MiB
        exact.append(1048576 - exact.size(), 'x');
        write_visual_selection_bytes(visuals, exact);
        selection = read_visual_selection(library);
        require(selection.present && selection.problems.empty(), "pvs: exactly 1 MiB accepted");
        require(selection.ids.size() == 1 && selection.ids[0] == "ab" && selection.first_lines.at("ab") == 1,
                "pvs: exactly 1 MiB still parses pack rows");
        remove_visual_selection_file(visuals);

        write_visual_selection_bytes(visuals, exact + "x");  // 1 MiB + 1 byte
        selection = read_visual_selection(library);
        require(selection.present, "pvs: over byte cap => present");
        require_visual_selection_problem(selection, 0, temporary.root, "pvs: 1 MiB + 1 byte");
        require(selection.ids.empty() && selection.first_lines.empty(),
                "pvs: byte-limit failure leaves no partial ids");
        remove_visual_selection_file(visuals);
    }

    // -- directory at visuals.txt: unreadable, one file-level issue -----------
    {
        fs::create_directory(visuals, ec);
        require(!ec, "pvs: create directory fixture");
        const mech3::PackVisualsSelection selection = read_visual_selection(library);
        require(selection.present, "pvs: directory => present (unreadable)");
        require(selection.ids.empty() && selection.first_lines.empty(), "pvs: directory => no ids");
        require_visual_selection_problem(selection, 0, temporary.root, "pvs: directory fixture");
        remove_visual_selection_file(visuals);
    }

    // -- file link / reparse point: mandatory, never skipped -------------------
    {
        write_visual_selection_bytes(visuals, "pack=real\n");
        const fs::path outside_target = temporary.root / "outside_target.txt";
        write_visual_selection_bytes(outside_target, "pack=real\n");
#ifdef _WIN32
        make_visual_test_file_reparse(visuals);  // regular file -> NTFS reparse point
#else
        fs::remove(visuals, ec);
        require(!ec, "pvs: clear regular file before symlink");
        fs::create_symlink(outside_target, visuals, ec);
        require(!ec, "pvs: create symlink fixture");
#endif
        const mech3::PackVisualsSelection selection = read_visual_selection(library);
        require(selection.present, "pvs: link => present (refused)");
        require(selection.ids.empty() && selection.first_lines.empty(), "pvs: link => no ids");
        require_visual_selection_problem(selection, 0, temporary.root, "pvs: link fixture");
        remove_visual_selection_file(visuals);  // drops the link/reparse point itself
        fs::remove(outside_target, ec);
    }

    // -- well-formed but unknown ids: reader performs no install lookup --------
    {
        write_visual_selection_bytes(visuals, "pack=ghost\npack=real\n");
        const mech3::PackVisualsSelection selection = read_visual_selection(library);
        require(selection.present && selection.problems.empty(), "pvs: unknown ids are clean");
        require(selection.ids.size() == 2 && selection.ids[0] == "ghost" && selection.ids[1] == "real",
                "pvs: reader returns well-formed ids without classification");
        require(selection.first_lines.at("ghost") == 1 && selection.first_lines.at("real") == 2,
                "pvs: unknown id lines");
        remove_visual_selection_file(visuals);
    }

}

// Ours (#971): loading a registered cockpit, and every load-time drop. Each drop
// logs cockpit-load-failed with its reason and leaves the pack's model loaded.
template <typename WritePack>
static void check_pack_cockpit_loads(const WritePack &write_pack,
                                     std::map<std::string, std::string> &payloads,
                                     const std::filesystem::path &directory,
                                     const nlohmann::json &model) {
    using Json = nlohmann::json;
    using prepared_fixture::CockpitQuad;
    const std::vector<CockpitQuad> quads{
        {"frame", {-1, -1, 2}, {2, 0, 0}, {0, 0.5f, 0}},
        {"screen", {-0.5f, -0.4f, 2}, {1, 0, 0}, {0, 0.4f, 0}},
        {"glass", {-1, 0.1f, 2}, {2, 0, 0}, {0, 0.9f, 0}}};
    const std::vector<std::string> names{"frame", "screen", "glass"};
    const std::string valid_marks =
        R"({"version":1,"glass":["glass"],"screens":[{"slot":0,"material":"screen"}]})";
    payloads["cockpit.mesh"] = prepared_fixture::cockpit_mesh(2, quads);
    payloads["cockpit.tex"] = prepared_fixture::cockpit_textures(names);
    payloads["cockpit.marks"] = valid_marks;
    const Json cockpit{{"kind", "cockpit"},
                       {"target", "mech-model:alpha"},
                       {"files",
                        {{"mesh", "cockpit.mesh"},
                         {"textures", "cockpit.tex"},
                         {"marks", "cockpit.marks"}}}};
    const auto load = [&](const std::string &id, const Json &visuals,
                          sdlfe::CoreCriticalAssets &options, std::string &diagnostics) {
        write_pack(id, visuals);
        std::vector<std::string> log;
        register_selected_pack_visuals(directory.string(), {id}, {}, options, log);
        std::unique_ptr<cc_mw3_re::PreparedModels> loaded;
        diagnostics = capture_visual_stderr([&] {
            loaded = std::make_unique<cc_mw3_re::PreparedModels>(options, options.materials);
        });
        return loaded;
    };

    // A valid BWMESH2 cockpit loads with all its batches, which also proves the
    // mesh stream is rewound after the version peek.
    sdlfe::CoreCriticalAssets valid_options;
    std::string diagnostics;
    auto valid = load("cockpit_valid", Json::array({cockpit, model}), valid_options, diagnostics);
    require(valid->loaded_assets().cockpits == 1 && valid->loaded_assets().lods == 1 &&
                diagnostics.find("cockpit-load-failed") == std::string::npos,
            "A valid pack cockpit did not load");

    // cockpit_owner: keyed by the mech the cockpit hangs under, never by the
    // native cockpit's own file name.
    {
        const auto mech_asset = std::make_shared<zcls::SourceAsset>();
        mech_asset->name = "mech_alpha.flt";
        const auto hud_asset = std::make_shared<zcls::SourceAsset>();
        hud_asset->name = "mech_alpha_hud.flt";
        std::unique_ptr<zcls::Node, int (*)(zcls::Node *)> mech(zcls::object3d_create(),
                                                                 zcls::tree_destroy);
        std::unique_ptr<zcls::Node, int (*)(zcls::Node *)> other(zcls::object3d_create(),
                                                                  zcls::tree_destroy);
        auto *torso = zcls::object3d_create();
        auto *hud = zcls::object3d_create();
        auto *own = zcls::object3d_create();
        require(mech && other && torso && hud && own &&
                    zcls::object3d_add_child(mech.get(), torso) == 0 &&
                    zcls::object3d_add_child(torso, hud) == 0 &&
                    zcls::object3d_add_child(torso, own) == 0,
                "Cockpit owner fixture allocation failed");
        mech->source_asset = torso->source_asset = own->source_asset = mech_asset;
        mech->source_asset_root = true;
        hud->source_asset = hud_asset;
        hud->source_asset_root = true;
        hud->loaded_as_cockpit = true; // As mech3::hud_model marks it.
        const auto owner = cc_mw3_re::cockpit_owner(hud);
        require(owner && owner->model == "alpha" && owner->mech_root == mech.get(),
                "An own cockpit was not keyed by its mech");
        hud_asset->name = "mech_thor_hud.flt";
        require(cc_mw3_re::cockpit_owner(hud)->model == "alpha",
                "A borrowed cockpit was keyed by its file name");
        hud_asset->name = "stock_cockpit.flt";
        require(cc_mw3_re::cockpit_owner(hud)->model == "alpha",
                "A borrowed stock tree was not keyed by its mech");
        // The note is an info line, so it goes to stdout.
        const auto note = capture_visual_stream(stdout, [&] {
            require(valid->cockpits().binding_for(hud) && valid->cockpits().binding_for(hud),
                    "A borrowed stock tree did not find its mech's cockpit");
        });
        require(std::count(note.begin(), note.end(), '\n') == 1 &&
                    note.find("stock_cockpit.flt (not a _hud.flt name)") != std::string::npos,
                "A non-_hud.flt cockpit root was not noted once");
        mech_asset->name = "mech_alpha_1.flt";
        require(cc_mw3_re::cockpit_owner(hud)->model == "alpha",
                "The distance LOD name was not mapped to its roster model");
        mech_asset->name = "mech_beta.flt";
        require(cc_mw3_re::cockpit_owner(hud)->model == "beta" &&
                    !valid->cockpits().binding_for(hud),
                "A cockpit was used for another mech");
        mech_asset->name = "mech_alpha.flt";
        own->source_asset_root = true;
        require(!cc_mw3_re::cockpit_owner(own), "A node of the mech's own tree was a cockpit");
        // The live false match: lod_switch hangs the distance-LOD tree's clone
        // (its own library root, asset mech_alpha_1.flt) under the mech root,
        // so by asset and parent it looks like a cockpit under a torso. Only
        // the tree hud_model loaded is one.
        {
            const auto lod_asset = std::make_shared<zcls::SourceAsset>();
            lod_asset->name = "mech_alpha_1.flt";
            auto *lod = zcls::object3d_create();
            require(lod && zcls::object3d_add_child(mech.get(), lod) == 0,
                    "Cockpit owner fixture could not hang the LOD tree");
            lod->source_asset = lod_asset;
            lod->source_asset_root = true;
            require(!cc_mw3_re::cockpit_owner(lod) && !valid->cockpits().binding_for(lod),
                    "A distance-LOD mech tree under the mech root was taken as a cockpit");
            lod->loaded_as_cockpit = true;
            require(cc_mw3_re::cockpit_owner(lod)->model == "alpha",
                    "The LOD fixture does not otherwise pass as a cockpit");
            require(zcls::object3d_remove_child(mech.get(), lod) == 0,
                    "Cockpit owner fixture could not detach the LOD tree");
            zcls::tree_destroy(lod);
        }
        hud->loaded_as_cockpit = false;
        require(!cc_mw3_re::cockpit_owner(hud),
                "A cockpit-shaped tree hud_model did not load was taken as a cockpit");
        hud->loaded_as_cockpit = true;
        require(zcls::object3d_add_child(other.get(), hud) == 0 && hud->parent_count() == 2,
                "Cockpit owner fixture could not share the root");
        require(!cc_mw3_re::cockpit_owner(hud), "A shared root was taken as a cockpit");
        require(zcls::object3d_remove_child(other.get(), hud) == 0 &&
                    zcls::object3d_remove_child(torso, hud) == 0 && hud->parent_count() == 0,
                "Cockpit owner fixture could not detach the root");
        require(!cc_mw3_re::cockpit_owner(hud), "A detached root was taken as a cockpit");
        zcls::tree_destroy(hud);
    }

    // The loaded cockpit for model alpha, found the way the renderer finds it:
    // through a cockpit root hung under an alpha mech's torso.
    const auto alpha_cockpit = [](const cc_mw3_re::PreparedModels &models) {
        const auto mech_asset = std::make_shared<zcls::SourceAsset>();
        mech_asset->name = "mech_alpha.flt";
        const auto hud_asset = std::make_shared<zcls::SourceAsset>();
        hud_asset->name = "mech_alpha_hud.flt";
        std::unique_ptr<zcls::Node, int (*)(zcls::Node *)> mech(zcls::object3d_create(),
                                                                 zcls::tree_destroy);
        auto *torso = zcls::object3d_create();
        auto *hud = zcls::object3d_create();
        require(mech && torso && hud && zcls::object3d_add_child(mech.get(), torso) == 0 &&
                    zcls::object3d_add_child(torso, hud) == 0,
                "Cockpit lookup fixture allocation failed");
        mech->source_asset = torso->source_asset = mech_asset;
        mech->source_asset_root = true;
        hud->source_asset = hud_asset;
        hud->source_asset_root = hud->loaded_as_cockpit = true;
        const auto *found = models.cockpits().binding_for(hud);
        require(found, "The loaded alpha cockpit was not found");
        return found;
    };
    // Batch 1 of the fixture mesh is drawn with material "screen".
    const auto screen_slot_of_batch_1 = [](const cc_mw3_re::PreparedCockpits::Cockpit &loaded) {
        std::optional<unsigned> slot;
        for (const auto &[screen_slot, batch] : loaded.screens)
            if (batch == 1)
                slot = screen_slot;
        return slot;
    };

    // A damage material is drawn only with its piece: kept out of the opaque
    // batches, glass and screens.
    payloads["cockpit.marks"] =
        R"({"version":1,"glass":["glass"],"damage":[{"material":"frame","piece":"hcrack02"}]})";
    {
        sdlfe::CoreCriticalAssets options;
        auto damaged = load("cockpit_damage", Json::array({cockpit}), options, diagnostics);
        const auto &loaded = *alpha_cockpit(*damaged);
        require(loaded.damage.size() == 1 && loaded.damage[0].second == 0 &&
                    loaded.damage[0].first == cc_mw3_re::DamagePiece::hcrack02 &&
                    std::find(loaded.opaque.begin(), loaded.opaque.end(), std::size_t{0}) ==
                        loaded.opaque.end() &&
                    loaded.screens.empty() && loaded.glass == std::vector<std::size_t>{2},
                "A damage material was not kept apart with its piece");
    }

    // The screen mark wins over glass for a material marked as both.
    payloads["cockpit.marks"] =
        R"({"version":1,"glass":["glass","screen"],"screens":[{"slot":3,"material":"screen"}]})";
    {
        sdlfe::CoreCriticalAssets options;
        auto both = load("cockpit_both", Json::array({cockpit}), options, diagnostics);
        require(both->loaded_assets().cockpits == 1, "A screen marked as glass dropped");
        const auto &loaded = *alpha_cockpit(*both);
        require(screen_slot_of_batch_1(loaded) == 3U &&
                    std::find(loaded.glass.begin(), loaded.glass.end(), std::size_t{1}) ==
                        loaded.glass.end() &&
                    loaded.glass == std::vector<std::size_t>{2},
                "A material marked as both screen and glass was not drawn as the screen");
    }

    // A material marked for two screen slots keeps the first, with one
    // warning, and the binding stays.
    payloads["cockpit.marks"] =
        R"({"version":1,"glass":["glass"],"screens":[{"slot":4,"material":"screen"},)"
        R"({"slot":2,"material":"screen"}]})";
    {
        sdlfe::CoreCriticalAssets options;
        auto twice = load("cockpit_twice", Json::array({cockpit}), options, diagnostics);
        require(twice->loaded_assets().cockpits == 1 &&
                    screen_slot_of_batch_1(*alpha_cockpit(*twice)) == 4U &&
                    alpha_cockpit(*twice)->screens.size() == 1,
                "A material marked for two screen slots did not keep its first slot");
        const auto warning = diagnostics.find("cockpit-screen-slot-repeated");
        require(warning != std::string::npos &&
                    diagnostics.find("cockpit-screen-slot-repeated", warning + 1) ==
                        std::string::npos &&
                    diagnostics.find("cockpit-marks-invalid") == std::string::npos &&
                    diagnostics.find("screen slots 4 and 2; the cockpit loads and keeps slot 4") !=
                        std::string::npos &&
                    diagnostics.find("cockpit-load-failed") == std::string::npos,
                "A material marked for two screen slots was not warned about once");
    }

    struct Drop {
        std::string name, file, bytes, reason;
    };
    std::string oversize = valid_marks;
    oversize.resize(cc_mw3_re::kCockpitMarksMaxBytes + 1, ' ');
    std::string many_glass = R"({"version":1,"glass":[)";
    for (int index = 0; index < 65; ++index)
        many_glass += (index ? ",\"g" : "\"g") + std::to_string(index) + "\"";
    many_glass += "]}";
    const std::vector<Drop> drops{
        {"bom", "cockpit.marks", "\xef\xbb\xbf" + valid_marks, "byte order mark"},
        {"duplicate", "cockpit.marks", R"({"version":1,"version":1,"glass":["glass"]})",
         "repeat a key"},
        {"unknown", "cockpit.marks", R"({"version":1,"glass":["glass"],"extra":1})",
         "unknown marks key"},
        {"version", "cockpit.marks", R"({"version":2,"glass":["glass"]})", "must be 1"},
        {"empty_glass", "cockpit.marks", R"({"version":1,"glass":[]})", "1 to 64 materials"},
        {"many_glass", "cockpit.marks", many_glass, "1 to 64 materials"},
        {"repeat_glass", "cockpit.marks", R"({"version":1,"glass":["glass","glass"]})", "twice"},
        {"repeat_slot", "cockpit.marks",
         R"({"version":1,"glass":["glass"],"screens":[{"slot":1,"material":"screen"},)"
         R"({"slot":1,"material":"frame"}]})",
         "appears more than once"},
        {"slot_16", "cockpit.marks",
         R"({"version":1,"glass":["glass"],"screens":[{"slot":16,"material":"screen"}]})",
         "0 to 15"},
        {"oversize", "cockpit.marks", oversize, "over 65536 bytes"},
        {"missing_material", "cockpit.marks", R"({"version":1,"glass":["visor"]})",
         "marks material `visor` is not in the mesh"},
        {"damage_piece", "cockpit.marks",
         R"({"version":1,"glass":["glass"],"damage":[{"material":"frame","piece":"crack04"}]})",
         "names no known piece"},
        {"damage_shape", "cockpit.marks",
         R"({"version":1,"glass":["glass"],"damage":[{"material":"frame"}]})",
         "exactly `material` and `piece`"},
        {"damage_repeat", "cockpit.marks",
         R"({"version":1,"glass":["glass"],"damage":[{"material":"frame","piece":"crack01"},)"
         R"({"material":"frame","piece":"ding01"}]})",
         "`damage` lists `frame` twice"},
        {"damage_glass", "cockpit.marks",
         R"({"version":1,"glass":["glass"],"damage":[{"material":"glass","piece":"crack01"}]})",
         "is also marked as glass or a screen"},
        {"damage_screen", "cockpit.marks",
         R"({"version":1,"glass":["glass"],"screens":[{"slot":0,"material":"screen"}],)"
         R"("damage":[{"material":"screen","piece":"ding02"}]})",
         "is also marked as glass or a screen"},
        {"damage_missing", "cockpit.marks",
         R"({"version":1,"glass":["glass"],"damage":[{"material":"crack","piece":"crack01"}]})",
         "marks material `crack` is not in the mesh"},
        {"bwmesh4", "cockpit.mesh", prepared_fixture::cockpit_mesh(4, quads),
         "cockpit-mesh-version: BWMESH4 is skinned"},
        {"bwmesh7", "cockpit.mesh", prepared_fixture::cockpit_mesh(7, quads),
         "cockpit-mesh-version: BWMESH7 needs the Orion hip-guard batches"},
        {"unreadable_mesh", "cockpit.mesh",
         prepared_fixture::cockpit_mesh(2, quads).substr(0, 60), "cockpit dropped:"},
        {"corrupt_textures", "cockpit.tex", "BWTEX9\0\0", "cockpit dropped:"},
        {"unfit_textures", "cockpit.tex", prepared_fixture::cockpit_textures({"frame"}),
         "mesh/texture batch mismatch"}};
    for (const auto &drop : drops) {
        const auto saved = payloads;
        payloads["cockpit.marks"] = valid_marks;
        payloads[drop.file] = drop.bytes;
        sdlfe::CoreCriticalAssets options;
        auto dropped = load("cockpit_" + drop.name, Json::array({cockpit, model}), options,
                            diagnostics);
        payloads = saved;
        const auto occurrences = [&](const std::string &text) {
            std::size_t count = 0;
            for (auto at = diagnostics.find(text); at != std::string::npos;
                 at = diagnostics.find(text, at + text.size()))
                ++count;
            return count;
        };
        const auto message =
            "A broken cockpit (" + drop.name + ") was not dropped alone with its reason";
        require(options.cockpits.size() == 1 && dropped->loaded_assets().cockpits == 0 &&
                    dropped->loaded_assets().lods == 1 &&
                    occurrences("cockpit-load-failed: Pack visuals cockpit_" + drop.name +
                                ": alpha cockpit dropped: ") == 1 &&
                    occurrences("cockpit-load-failed") == 1 && occurrences(drop.reason) >= 1 &&
                    occurrences("; using native cockpit") == 1,
                message.c_str());
    }
    payloads["cockpit.marks"] = valid_marks;

    // A cockpit-only pack keeps prepared lighting: the cockpit is lit like a model.
    sdlfe::CoreCriticalAssets lit;
    lit.lighting = "normal";
    std::vector<std::string> log;
    write_pack("cockpit_only", Json::array({cockpit}));
    register_selected_pack_visuals(directory.string(), {"cockpit_only"}, {}, lit, log);
    const auto sanitized = cc_mw3_re::sanitize_prepared_assets(lit);
    require(sanitized.lighting == "normal", "A cockpit-only pack turned prepared lighting off");
    std::unique_ptr<cc_mw3_re::PreparedModels> cockpit_only;
    capture_visual_stderr([&] {
        cockpit_only = std::make_unique<cc_mw3_re::PreparedModels>(sanitized, sanitized.materials);
    });
    require(!cockpit_only->empty() && cockpit_only->loaded_assets().lods == 0,
            "A cockpit-only pack left the prepared models empty");
    sdlfe::CoreCriticalAssets bare;
    bare.lighting = "normal";
    require(cc_mw3_re::sanitize_prepared_assets(bare).lighting == "off",
            "Prepared lighting stayed on with no models and no cockpits");
    // Later packs in this check must not carry the cockpit files.
    for (const char *file : {"cockpit.mesh", "cockpit.tex", "cockpit.marks"})
        payloads.erase(file);
}

static void check_pack_visuals(const std::string &rework_case = "") {
    using Json = nlohmann::json;
    namespace fs = std::filesystem;
    const auto directory =
        fs::temp_directory_path() /
        ("mw3_pack_visuals_" +
         std::to_string(std::chrono::high_resolution_clock::now().time_since_epoch().count()));
    fs::create_directories(directory);
    const auto previous_catalog = platform::prepared::configured_skin_catalog();
    struct Cleanup {
        fs::path directory;
        std::shared_ptr<const platform::prepared::SkinCatalog> catalog;
        ~Cleanup() {
            platform::prepared::configured_skin_catalog() = catalog;
            std::error_code error;
            fs::remove_all(directory, error);
        }
    } cleanup{directory, previous_catalog};
    const auto reset_catalog = [] {
        platform::prepared::configured_skin_catalog() =
            std::make_shared<const platform::prepared::SkinCatalog>();
    };
    reset_catalog();
    auto model = Json{{"kind", "model"},
                      {"target", "mech-model:authored"},
                      {"lod", 0},
                      {"files",
                       {{"mesh", "model.mesh"},
                        {"textures", "model.tex"},
                        {"normals", "model.nrm"},
                        {"materials", "model.sfm"}}}};
    auto skin = Json{{"kind", "skin"},
                     {"target", "mech-model:authored"},
                     {"name", "Paint"},
                     {"files", {{"textures", "skin.tex"}, {"normals", "skin.nrm"}}}};
    const auto mesh_bytes = prepared_fixture::mesh(2);
    std::istringstream mesh_input(mesh_bytes);
    const auto mesh = platform::prepared::read_mesh(mesh_input);
    const auto materials = build_single_batch_bwsfm1(
        mw34::materials::compute_mesh_uv_hash(mesh.batches, 0, mesh.batches.size()),
        "authored:close", "authored", 0.f, 0.f, 0.5f);
    const auto lod_textures = [](bool distant) {
        prepared_fixture::Bytes out;
        out.value.assign("BWTEX1\0\0", 8);
        out.u32(1); // One batch, two authored images, different per-file batch maps.
        out.u32(2);
        out.u32(distant ? 1 : 0);
        for (const auto color : {uint16_t(0xf800), uint16_t(0x07e0)}) {
            out.name(color == 0xf800 ? "authored-red" : "authored-green");
            out.u32(1);
            out.u32(1);
            out.u64(0);
            out.value += char(color & 255);
            out.value += char(color >> 8);
        }
        return out.value;
    };
    auto skin_normal_bytes = prepared_fixture::normals();
    skin_normal_bytes[52] = 2;
    skin_normal_bytes += skin_normal_bytes.substr(skin_normal_bytes.size() - 4);
    const auto skin_normal_hash = mw34::materials::normal_hash(skin_normal_bytes.data() + 68, 8);
    for (unsigned byte = 0; byte != 8; ++byte)
        skin_normal_bytes[60 + byte] = char(skin_normal_hash >> (byte * 8));
    std::map<std::string, std::string> payloads{{"close.bwtex", lod_textures(false)},
                                                      {"far.bwtex", lod_textures(true)},
                                                      {"model.mesh", mesh_bytes},
                                                      {"model.tex", prepared_fixture::textures()},
                                                      {"model.nrm", prepared_fixture::normals()},
                                                      {"skin.nrm", skin_normal_bytes},
                                                      {"model.sfm", materials},
                                                      {"skin.tex", prepared_fixture::textures()},
                                                      {"registry.json", "{}"},
                                                      {"gameplay/mod.txt", "name=Example\n"}};
    const auto write_pack = [&](const std::string &id, const Json &visuals) {
        const auto folder = directory / id;
        Json manifest{{"schema_version", 3},
                      {"game_id", "mw3"},
                      {"id", id},
                      {"name", "Example"},
                      {"version", "1.0.0"},
                      {"min_engine_version", "0.0.0"},
                      {"gameplay", {{"root", "gameplay"}}},
                      {"files", Json::object()},
                      {"visuals", visuals}};
        for (const auto &[name, bytes] : payloads) {
            fs::create_directories((folder / name).parent_path());
            std::ofstream(folder / name, std::ios::binary) << bytes;
            platform::integrity::Sha256 sha;
            sha.update(bytes.data(), bytes.size());
            manifest["files"][name] = {{"sha256", sha.hex()}, {"bytes", bytes.size()}};
        }
        std::ofstream(folder / "pack.json") << manifest.dump();
        return manifest;
    };
    const auto log_count = [](const auto &log, const std::string &text) {
        return std::count_if(log.begin(), log.end(), [&](const auto &line) {
            return line.find(text) != std::string::npos;
        });
    };
#include "pack_visual_rework_checks.inc"
#include "pack_visual_review_checks.inc"
    if (rework_case.empty() || rework_case == "skin_lod_emission") {
        reset_catalog();
        auto close = model;
        close["files"] = {{"mesh", "model.mesh"}, {"textures", "close.bwtex"}, {"emission", "eyes.emission"}};
        auto far = close;
        far["lod"] = 1;

        // The same emissive image moves to slot 1 in the compatible skin.
        // The incompatible skin retains its material name, size, and opaque
        // tag but changes one pixel.
        auto compatible = lod_textures(true);
        auto image = compatible.begin() + 20; // The header and one batch index.
        std::rotate(image, image + 50, compatible.end()); // 48-byte header and one RGB565 pixel.
        auto changed = compatible;
        changed.back() ^= 1;
        payloads["keep.bwtex"] = compatible;
        payloads["changed.bwtex"] = changed;

        const std::array<char, 2> pixels{0, char(0xf8)};
        prepared_fixture::Bytes emitter;
        emitter.value.assign("BWMEM1\0\0", 8);
        emitter.u32(1);
        emitter.u64(mw34::materials::compute_mesh_uv_hash(mesh.batches, 0, mesh.batches.size()));
        emitter.name("eyes");
        emitter.u32(0);
        emitter.name(mesh.batches.front().owner.c_str());
        emitter.name("authored-red");
        emitter.u32(1);
        emitter.u32(1);
        emitter.u64(mw34::materials::normal_hash(pixels.data(), pixels.size()));
        emitter.f32(.35f);
        emitter.u32(1);
        emitter.u32(1);
        for (auto value : {0.f, 0.f, 1.f, 1.f}) emitter.f32(value);
        emitter.name("eye-light");
        for (auto value : {0.f, 0.f, 2.f, 1.f, .01f, .01f, 1.f, .1f}) emitter.f32(value);
        payloads["eyes.emission"] = emitter.value;

        auto repaint = skin, keep = skin;
        repaint["name"] = "Changed";
        repaint["files"] = {{"textures", "changed.bwtex"}};
        keep["name"] = "Preserved";
        keep["files"] = {{"textures", "keep.bwtex"}};
        write_pack("emission-skins", Json::array({close, far, repaint, keep}));
        std::vector<std::string> messages;
        sdlfe::CoreCriticalAssets options;
        register_selected_pack_visuals(directory.string(), {"emission-skins"}, {}, options, messages);
        const auto catalog = platform::prepared::configured_skin_catalog();
        require(catalog->size() == 2 && catalog->front().name == "Changed" && catalog->back().name == "Preserved",
                "Emission fixture lost its two named skins");
        cc_mw3_re::PreparedModels loaded(options);
        for (const auto *asset : {"mech_authored.flt", "mech_authored_1.flt"}) {
            prepared_fixture::DonorTree tree("", false);
            tree.asset->name = asset;
            auto *panel = tree.controls.at("panel");
            const auto check = [&](int index, bool skinned, bool emits) {
                panel->prepared_skin_index = index;
                const auto draw = loaded.draw(tree.context());
                require(draw.replace && draw.batches.size() == 1 && draw.batches[0].texture &&
                            bool(draw.batches[0].texture_owner) == skinned,
                        "Emission test lost its expected prepared draw or skin");
                const auto *emission = draw.batches[0].emission;
                require(bool(emission) == emits, "Wrong emission policy for the selected skin");
                if (emission)
                    require(emission->regions.size() == 1 && emission->anchors.size() == 1,
                            "Emission test lost the glow region or spill anchor");
            };
            check(0, false, true);
            check(-3, true, true);
            check(-2, true, false);
            check(-3, true, true);
            check(-99, false, true);
            loaded.clear_skin_cache();
            check(-3, true, true);
        }
        payloads.erase("keep.bwtex");
        payloads.erase("changed.bwtex");
        payloads.erase("eyes.emission");
        reset_catalog();
        std::puts("ok pack_visuals_skin_lod_emission");
        if (!rework_case.empty()) return;
    }
    // Exercise the real registered catalogue, lazy cache and draw for both LODs.
    if (rework_case.empty() || rework_case.rfind("skin_lod_normals_", 0) == 0) {
        for (const auto *name : {"pair", "legacy", "fallback", "fallback_far", "absent",
                                 "absent_far", "bad", "bad_far", "bad_hash", "warnings", "bytes"}) {
            if (!rework_case.empty() && rework_case != std::string("skin_lod_normals_") + name)
                continue;
            reset_catalog();
            const std::string test_case(name);
            const bool missing_lod = test_case == "fallback" || test_case == "fallback_far";
            const int source_lod = test_case == "fallback_far" ? 1 : 0;
            int absent_lod = -1, bad_lod = -1;
            if (test_case == "absent") absent_lod = 0;
            if (test_case == "absent_far") absent_lod = 1;
            if (test_case == "bad") bad_lod = 0;
            if (test_case == "bad_far") bad_lod = 1;
            if (test_case == "bad_hash" || test_case == "warnings") bad_lod = 0;
            const auto normal_lod_for = [&](int lod) {
                if (missing_lod) return source_lod;
                if (test_case == "legacy") return 0;
                return lod;
            };
            auto near_model = model, far_model = model;
            near_model["files"].erase("materials");
            far_model = near_model;
            far_model["lod"] = 1;
            auto near_skin = skin, far_skin = skin;
            near_skin["lod"] = 0;
            far_skin["lod"] = 1;
            near_skin["files"]["normals"] = "near.nrm";
            far_skin["files"]["normals"] = "far.nrm";
            if (absent_lod >= 0) (absent_lod ? far_skin : near_skin)["files"].erase("normals");
            if (bad_lod >= 0) (bad_lod ? far_skin : near_skin)["files"]["normals"] = "bad.nrm";
            if (test_case == "legacy") near_skin.erase("lod");
            Json bindings = Json::array({near_model, far_model});
            if (!missing_lod || source_lod == 0) bindings.push_back(near_skin);
            if ((missing_lod && source_lod == 1) || (!missing_lod && test_case != "legacy"))
                bindings.push_back(far_skin);
            auto document = write_pack("skin-normals", bindings);
            const auto normal_bytes = [](uint32_t pixel, bool wrong_size = false) {
                auto bytes = prepared_fixture::normals(pixel);
                // Albedo fixture is 2 x 1. Preserve BWNRM2 content validation.
                bytes[52] = wrong_size ? 1 : 2;
                if (!wrong_size) bytes += bytes.substr(bytes.size() - 4);
                const auto hash =
                    mw34::materials::normal_hash(bytes.data() + 68, bytes.size() - 68);
                for (unsigned i = 0; i != 8; ++i) bytes[60 + i] = char(hash >> (i * 8));
                return bytes;
            };
            review_store(document, "skin-normals", "near.nrm", normal_bytes(0xffff80ff));
            review_store(document, "skin-normals", "far.nrm", normal_bytes(0xffff0080));
            auto bad_normal = normal_bytes(0xffff80ff, test_case != "bad_hash");
            if (test_case == "bad_hash") bad_normal.back() ^= 1;
            review_store(document, "skin-normals", "bad.nrm", bad_normal);
            sdlfe::CoreCriticalAssets options;
            std::vector<std::string> messages;
            register_selected_pack_visuals(
                directory.string(), {"skin-normals"}, {}, options, messages);
            if (test_case == "warnings") {
                // Each new model cache reports its own decode refusal. More than
                // ten failures must survive the shared MW3_LOG call-site limit.
                for (int attempt = 0; attempt != 12; ++attempt) {
                    cc_mw3_re::PreparedModels refused(options);
                    prepared_fixture::DonorTree tree("", false);
                    tree.asset->name = "mech_authored.flt";
                    tree.controls.at("panel")->prepared_skin_index = -2;
                    const auto warning =
                        capture_visual_warning([&] { refused.draw(tree.context()); });
                    require(warning.find("normal-map/albedo dimensions mismatch") !=
                                std::string::npos,
                            "Pack skin decode warning was suppressed");
                    require(capture_visual_stderr([&] { refused.draw(tree.context()); }).empty(),
                            "Cached pack skin failure logged twice");
                }
                continue;
            }
            const auto &record = platform::prepared::configured_skin_catalog()->front();
            for (int lod = 0; lod != 2; ++lod) {
                const int normal_lod = normal_lod_for(lod);
                std::string file = normal_lod ? "far.nrm" : "near.nrm";
                if (lod == bad_lod) file = "bad.nrm";
                const auto expected = lod == absent_lod ? std::string{} :
                    (directory / "skin-normals" / file).generic_string();
                require(record.normals[lod] == expected,
                        "Skin registration lost the winning LOD normal companion");
            }
            cc_mw3_re::PreparedModels loaded(options);
            require(loaded.skin_cache_bytes() == 0, "Skin normals decoded eagerly");
            cc_mw3_re::PreparedModelDraw retained;
            for (int lod = 0; lod != 2; ++lod) {
                prepared_fixture::DonorTree tree("", false);
                tree.asset->name = lod ? "mech_authored_1.flt" : "mech_authored.flt";
                const auto primary = loaded.draw(tree.context());
                tree.controls.at("panel")->prepared_skin_index = -2;
                cc_mw3_re::PreparedModelDraw selected;
                const auto warning =
                    capture_visual_stderr([&] { selected = loaded.draw(tree.context()); });
                require(selected.batches.size() == 1, "Skin normal fixture did not draw");
                const auto &batch = selected.batches[0];
                if (lod == bad_lod) {
                    const auto problem = test_case == "bad_hash"
                        ? "normal-map content hash mismatch"
                        : "normal-map/albedo dimensions mismatch";
                    require(!batch.texture_owner && !batch.normal_owner &&
                                batch.normal == primary.batches[0].normal &&
                                warning.find(problem) != std::string::npos,
                            "Bad skin normals were not refused with a clear message");
                } else if (lod == absent_lod) {
                    require(batch.texture_owner && !batch.normal_owner &&
                                batch.normal == primary.batches[0].normal,
                            "Skin without normals did not retain model normals");
                } else {
                    const int normal_lod = normal_lod_for(lod);
                    const uint32_t pixel = normal_lod ? 0xffff0080 : 0xffff80ff;
                    require(batch.texture_owner && batch.normal && batch.normal->pixels[0] == pixel,
                            "Registered skin normals did not reach the selected LOD draw");
                }
                if (test_case == "bytes") {
                    // One texture binding + 2 RGB565 pixels + one normal binding + 2 RGBA pixels.
                    require(loaded.skin_cache_bytes() == size_t(20),
                            "Skin cache omitted normal bindings or pixels from its byte budget");
                    loaded.set_skin_cache_budget_for_test(1);
                    if (!lod) retained = selected;
                    else require(loaded.skin_cache_evictions() == 1 &&
                                     retained.batches[0].normal->pixels[0] == 0xffff80ff,
                                 "Skin normal pixels died with cache eviction");
                }
            }
            std::printf("ok pack_visuals_skin_lod_normals_%s\n", name);
        }
        reset_catalog();
        if (!rework_case.empty()) return;
    }
    const auto check_skin_lod = [&](const std::string &test_case,
                                    const std::string &chassis = "authored",
                                    bool fresh_catalog = true) {
        auto close = skin, distant_skin = skin, legacy = skin;
        const auto target = "mech-model:" + chassis;
        close["target"] = target;
        distant_skin["target"] = target;
        legacy["target"] = target;
        close["lod"] = 0;
        distant_skin["lod"] = 1;
        close["files"] = {{"textures", "close.bwtex"}};
        distant_skin["files"] = {{"textures", "far.bwtex"}};
        legacy["files"] = distant_skin["files"];
        auto close_model = model, far_model = model;
        close_model["target"] = target;
        close_model["files"].erase("normals");
        close_model["files"].erase("materials");
        far_model = close_model;
        far_model["lod"] = 1;
        write_pack("models", Json::array({close_model, far_model}));
        const auto run = [&](const std::vector<std::string> &ids, const std::string &close_pack,
                             const std::string &close_file, const std::string &far_pack,
                             const std::string &far_file, int missing = -1) {
            if (fresh_catalog) reset_catalog();
            std::vector<std::string> messages;
            sdlfe::CoreCriticalAssets options;
            auto selected = ids;
            selected.push_back("models");
            register_selected_pack_visuals(directory.string(), selected, {}, options, messages);
            const auto catalog = platform::prepared::configured_skin_catalog();
            require(catalog->size() == 1, "Per-LOD skin must have one Lab identity");
            const auto &record = catalog->front();
            require(record.chassis == chassis && record.name == "Paint",
                    "Consecutive registration retained another mech's skin identity");
            size_t lab_rows = 0;
            platform::prepared::for_each_model_skin(
                *catalog, chassis, [&](const auto &entry, int32_t index) {
                    require(&entry == &record && index == -2,
                            "Lab identity and renderer selection disagree");
                    ++lab_rows;
                });
            require(lab_rows == 1, "Skin must appear exactly once in this mech's Lab rows");
            const auto path = [&](const std::string &pack, const std::string &file) {
                return (directory / pack / file).generic_string();
            };
            require(record.textures[0] == path(close_pack, close_file) &&
                        record.textures[1] == path(far_pack, far_file),
                    "Per-LOD winners or deferred fallback chose the wrong file");
            require(record.pack_files[0] && record.pack_files[1] &&
                        record.pack_files[0]->files.count(record.textures[0]) &&
                        record.pack_files[1]->files.count(record.textures[1]),
                    "Each winning LOD must retain its own pack admission");
            const auto fallback_count = log_count(messages, "visual-skin-lod-fallback");
            require(fallback_count == (missing == -1 ? 0 : 1),
                    "Skin fallback warning must occur once only for an incomplete pair");
            if (missing != -1) {
                const auto owner = missing == 0 ? far_pack : close_pack;
                const auto expected = "Model " + chassis + " uses LOD " +
                    std::to_string(1 - missing) + " from pack " + owner + " for missing LOD " +
                    std::to_string(missing) + ".";
                require(log_count(messages, expected) == 1,
                        "Fallback warning lost model, LODs or owner");
                const auto warning = capture_visual_warning([&] {
                    platform::prepared::log_pack_visuals(messages);
                });
                require(warning.find("visual-skin-lod-fallback") != std::string::npos,
                        "Fallback did not reach the startup warning log");
            }
            require(record.pack_files[0]->payload_reads == 0 &&
                        record.pack_files[1]->payload_reads == 0,
                    "Skin registration decoded payloads prematurely");
            cc_mw3_re::PreparedModels loaded(options);
            require(loaded.loaded_assets().lods == 2, "Both fixture LOD models must load");
            for (int lod = 0; lod != 2; ++lod) {
                const auto file = lod ? far_file : close_file;
                const auto expected_map = file == "far.bwtex" ? 1u : 0u;
                const uint16_t expected_color = expected_map ? 0x07e0 : 0xf800;
                const auto asset = "mech_" + chassis + (lod ? "_1.flt" : ".flt");
                const auto texture = loaded.resolve_skin(asset, -2);
                require(texture && texture->bindings == std::vector<uint32_t>{expected_map},
                        "Skin decoder did not retain the selected LOD batch map");
                prepared_fixture::DonorTree tree("", false);
                tree.asset->name = asset;
                tree.controls.at("panel")->prepared_skin_index = -2;
                const auto draw = loaded.draw(tree.context());
                require(draw.replace && draw.batches.size() == 1 && draw.batches[0].texture &&
                            draw.batches[0].texture->pixels == std::vector<uint16_t>{expected_color},
                        "Prepared draw did not use this LOD's authored skin image");
            }
        };
        if (test_case == "pair") {
            write_pack("pair", Json::array({distant_skin, close})); // Array order cannot decide LOD.
            run({"pair"}, "pair", "close.bwtex", "pair", "far.bwtex");
        } else if (test_case == "legacy") {
            // Not "legacy": the explicit-route rework fixture leaves that pack
            // folder as a junction in this shared library, which registration
            // must refuse. This case tests an LOD-less skin, not a linked pack.
            write_pack("lod-legacy", Json::array({legacy}));
            run({"lod-legacy"}, "lod-legacy", "far.bwtex", "lod-legacy", "far.bwtex");
        } else if (test_case == "fallback") {
            write_pack("close", Json::array({close}));
            run({"close"}, "close", "close.bwtex", "close", "close.bwtex", 1);
            write_pack("far", Json::array({distant_skin}));
            run({"far"}, "far", "far.bwtex", "far", "far.bwtex", 0);
        } else if (test_case == "priority") {
            write_pack("early", Json::array({close}));
            write_pack("later", Json::array({legacy}));
            write_pack("last", Json::array({distant_skin}));
            run({"early", "later", "last"}, "early", "close.bwtex", "later", "far.bwtex");
            run({"later", "early"}, "later", "far.bwtex", "later", "far.bwtex");
            // Explicit per-LOD winners from separate packs also complete a pair.
            run({"early", "last"}, "early", "close.bwtex", "last", "far.bwtex");
        } else
            require(false, "Unknown skin LOD case");
    };
    if (rework_case.empty() || rework_case == "skin_lod_registrations") {
        reset_catalog();
        // Unlike the isolated cases below, registration itself must retire the
        // previous pack skins. Reuse the Lab name across mechs, then reload the
        // same mech with different LOD winners and fallback directions.
        for (const auto &[test_case, chassis] :
             std::vector<std::pair<std::string, std::string>>{
                 {"legacy", "authored"}, {"pair", "alternate"}, {"pair", "alternate"},
                 {"fallback", "authored"}, {"priority", "authored"},
                 {"legacy", "authored"}}) {
            check_skin_lod(test_case, chassis, false);
        }
        reset_catalog();
        std::puts("ok pack_visuals_skin_lod_registrations");
        if (!rework_case.empty()) return;
    }
    if (rework_case.empty() || rework_case.rfind("skin_lod_", 0) == 0) {
        for (const auto *test_case : {"pair", "legacy", "fallback", "priority"}) {
            if (!rework_case.empty() && rework_case != std::string("skin_lod_") + test_case)
                continue;
            check_skin_lod(test_case);
            std::printf("ok pack_visuals_skin_lod_%s\n", test_case);
        }
        reset_catalog();
        if (!rework_case.empty())
            return;
    }
    write_pack("first", Json::array({model, skin}));
    write_pack("second", Json::array({model}));
    std::vector<std::string> log;
    sdlfe::CoreCriticalAssets pack_options;
    register_selected_pack_visuals(directory.string(), {}, {}, pack_options, log);
    require(pack_options.empty() && log.empty(), "Empty selection enabled visuals");
    register_selected_pack_visuals("", {}, {}, pack_options, log);
    require(pack_options.empty() && log.empty(), "Plain start changed prepared state");

    register_selected_pack_visuals(directory.string(), {"first", "second", "second"}, {}, pack_options, log);
    require(pack_options.models.size() == 1 && pack_options.normals.size() == 1 &&
                pack_options.materials.size() == 1,
            "Pack did not register every model role");
    const auto path = [&](const std::string &pack, const std::string &name) {
        return (directory / pack / name).generic_string();
    };
    sdlfe::CoreCriticalAssets explicit_options;
    explicit_options.models.push_back(
        {"authored", "0", path("first", "model.mesh"), path("first", "model.tex")});
    explicit_options.normals.push_back({"authored", "0", path("first", "model.nrm")});
    explicit_options.materials.push_back({"authored", "0", path("first", "model.sfm")});
    const auto &actual = pack_options.models.front();
    const auto &expected = explicit_options.models.front();
    require(std::tie(actual.chassis, actual.lod, actual.mesh, actual.textures) ==
                    std::tie(expected.chassis, expected.lod, expected.mesh, expected.textures) &&
                pack_options.normals.front().path == explicit_options.normals.front().path &&
                pack_options.materials.front().path == explicit_options.materials.front().path,
            "Schema 3 state differs from --cc-model/--cc-model-normals/--cc-model-materials state");
    require(log_count(log, "second:") == 1 &&
                log_count(log, "first selection from first wins") == 1,
            "Losing pack was not logged exactly once");
    require(log_count(log, "normals ignored") == 0,
            "Registered skin normals still emit the retired ignored warning");
    const auto catalog = platform::prepared::configured_skin_catalog();
    require(catalog->size() == 1 && catalog->front().chassis == "authored" &&
                catalog->front().name == "Paint" &&
                catalog->front().textures[0] == path("first", "skin.tex") &&
                catalog->front().textures[1] == path("first", "skin.tex") &&
                catalog->front().normals[0] == path("first", "skin.nrm") &&
                catalog->front().normals[1] == path("first", "skin.nrm"),
            "Pack skins did not use the shared model-keyed catalogue");
    register_selected_pack_visuals("", {}, {}, explicit_options, log);
    auto explicit_catalog = *catalog;
    for (auto &record : explicit_catalog) { record.pack_files = {}; record.normals = {}; }
    platform::prepared::configured_skin_catalog() =
        std::make_shared<const platform::prepared::SkinCatalog>(std::move(explicit_catalog));
    const auto pack_files = pack_options.models.front().pack_source->files;
    require(pack_files->payload_reads == 0, "Equivalence fixture performed premature pack reads");
    cc_mw3_re::PreparedModels explicit_models(explicit_options, explicit_options.materials);
    require(pack_files->payload_reads == 0, "Explicit equivalence side performed strict pack I/O");
    platform::prepared::configured_skin_catalog() = catalog;
    cc_mw3_re::PreparedModels pack_models(pack_options, pack_options.materials);
    require(explicit_models.loaded_assets().pack_lods == 0 &&
                pack_models.loaded_assets().pack_lods == 1,
            "Equivalence test did not compare distinct explicit and pack loaders");
    const auto loaded = pack_models.loaded_assets();
    require(loaded.lods == 1 && loaded.normals == 1 && loaded.materials == 1,
            "Prepared renderer did not decode schema 3 payloads");
    prepared_fixture::DonorTree tree("", false);
    tree.asset->name = "mech_authored.flt";
    auto context = tree.context();
    const auto pack_draw = pack_models.draw(context);
    const auto explicit_draw = explicit_models.draw(context);
    require(pack_draw.replace && explicit_draw.replace && pack_draw.batches.size() == 1 &&
                pack_draw.batches[0].batch->vertices == explicit_draw.batches[0].batch->vertices &&
                pack_draw.batches[0].texture->pixels == explicit_draw.batches[0].texture->pixels,
            "Pack route changed prepared draw data");
    int visits = 0;
    platform::prepared::for_each_model_skin(
        *catalog, "authored", [&](const auto &, int32_t identity) {
            ++visits;
            tree.controls.at("panel")->prepared_skin_index = identity;
            require(pack_models.draw(context).batches.size() == 1 &&
                        pack_models.resolve_skin("mech_authored.flt", identity),
                    "Catalogue selection did not reach the renderer");
        });
    require(visits == 1, "Model-keyed Lab catalogue did not expose pack skin");

    log.clear();
    auto explicit_wins = explicit_options;
    register_selected_pack_visuals(directory.string(), {"second"}, {}, explicit_wins, log);
    require(explicit_wins.models.size() == 1 &&
                explicit_wins.models.front().mesh == expected.mesh &&
                log_count(log, "explicit --cc-model wins") == 1,
            "Explicit model precedence changed");
    auto distance = model;
    distance["lod"] = 1;
    distance["files"].erase("materials");
    write_pack("distance", Json::array({distance}));
    sdlfe::CoreCriticalAssets per_lod;
    register_selected_pack_visuals(directory.string(), {"first", "distance"}, {}, per_lod, log);
    require(per_lod.models.size() == 2, "Pack precedence incorrectly claimed the whole model");
    cc_mw3_re::PreparedModels both_lods(per_lod, per_lod.materials);
    require(both_lods.loaded_assets().lods == 2, "Distance model binding did not decode");
    auto hyphen = distance;
    hyphen["target"] = "mech-model:custom-model";
    write_pack("hyphen", Json::array({hyphen}));
    sdlfe::CoreCriticalAssets hyphen_options;
    register_selected_pack_visuals(directory.string(), {"hyphen"}, {}, hyphen_options, log);
    cc_mw3_re::PreparedModels hyphen_model(hyphen_options, hyphen_options.materials);
    require(hyphen_model.loaded_assets().lods == 1, "Contract model name with hyphen was rejected");
    auto bare = distance;
    bare["files"].erase("normals");
    write_pack("bare", Json::array({bare}));
    sdlfe::CoreCriticalAssets bare_options;
    bare_options.lighting = "normal";
    register_selected_pack_visuals(directory.string(), {"bare"}, {}, bare_options, log);
    cc_mw3_re::PreparedModels bare_model(bare_options, bare_options.materials);
    require(bare_model.loaded_assets().lods == 1,
            "A pack without optional normals stopped normal-lighting startup");

    // #1315: the mods change inside one process. The renderer finds its GPU copies by address,
    // so a model must keep its addresses while it is not selected, and must not be read again.
    {
        sdlfe::CoreCriticalAssets nothing_selected;
        cc_mw3_re::PreparedModels switched(per_lod, per_lod.materials);
        const std::vector<std::string> both_assets{"mech_authored.flt", "mech_authored_1.flt"};
        const auto before = switched.resources_for_assets(both_assets);
        require(before.matched_source_assets == 2 && !before.rigid_batches.empty() &&
                    !before.textures.empty(),
                "Mod switch fixture has no prepared resources");
        std::vector<std::size_t> reads;
        for (const auto &binding : per_lod.models)
            reads.push_back(binding.pack_source->files->payload_reads);

        switched.select(nothing_selected, {});
        require(switched.empty() && !switched.has_binding(context) &&
                    switched.resources_for_assets(both_assets).matched_source_assets == 0,
                "A model stayed active after its mod was taken out");

        // Back again with another model in front, so the order and the count differ too.
        auto more = hyphen_options;
        more.models.insert(more.models.end(), per_lod.models.begin(), per_lod.models.end());
        more.normals.insert(more.normals.end(), per_lod.normals.begin(), per_lod.normals.end());
        switched.select(more, per_lod.materials);
        const auto after = switched.resources_for_assets(both_assets);
        require(switched.loaded_assets().lods == 3 && after.rigid_batches == before.rigid_batches &&
                    after.textures == before.textures && after.normals == before.normals,
                "A model selected again changed its addresses");
        for (std::size_t index = 0; index < reads.size(); ++index)
            require(per_lod.models[index].pack_source->files->payload_reads == reads[index],
                    "A model selected again was read from its files again");

        // The same names from another pack are other files.
        sdlfe::CoreCriticalAssets other_pack;
        register_selected_pack_visuals(directory.string(), {"second"}, {}, other_pack, log);
        switched.select(other_pack, other_pack.materials);
        const auto replaced = switched.resources_for_assets({"mech_authored.flt"});
        require(switched.loaded_assets().lods == 1 && replaced.textures != before.textures,
                "Another pack's model reused the first pack's files");
        std::puts("ok pack_visuals_selected_again_after_mod_switch");
    }

    model["needs_gameplay"] = true;
    write_pack("gated", Json::array({model}));
    sdlfe::CoreCriticalAssets gated;
    log.clear();
    register_selected_pack_visuals(directory.string(), {"gated"}, {path("second", "gameplay")}, gated, log);
    require(gated.models.empty() && log_count(log, "needs_gameplay root is not mounted") == 1,
            "Unrelated mounted mod enabled needs_gameplay");
    register_selected_pack_visuals(directory.string(), {"gated"}, {path("gated", "gameplay")}, gated, log);
    require(gated.models.size() == 1, "Mounted gameplay root did not enable its visual");

    const Json registry{{"registry", "registry.json"}};
    const Json cockpit_files{
        {"mesh", "registry.json"}, {"textures", "registry.json"}, {"marks", "registry.json"}};
    const Json cockpit{
        {"kind", "cockpit"}, {"target", "mech-model:thor"}, {"files", cockpit_files}};
    write_pack("deferred",
               Json::array({{{"kind", "environment"}, {"target", "world:c1"}, {"files", registry}},
                            {{"kind", "ui"}, {"target", "game:mw3"}, {"files", registry}},
                            {{"kind", "music"}, {"target", "game:mw3"}, {"files", registry}},
                            {{"kind", "cinematic"}, {"target", "game:mw3"}, {"files", registry}},
                            cockpit}));
    sdlfe::CoreCriticalAssets deferred;
    log.clear();
    register_selected_pack_visuals(directory.string(), {"deferred"}, {}, deferred, log);
    require(deferred.models.empty() && log_count(log, "not handled here yet") == 4,
            "Deferred kinds were not recognised and logged");
    // #971: a valid cockpit binding registers for its roster model.
    require(deferred.cockpits.size() == 1 && deferred.cockpits[0].model == "thor" &&
                deferred.cockpits[0].marks == deferred.cockpits[0].mesh &&
                deferred.cockpits[0].pack_source &&
                deferred.cockpits[0].pack_source->pack == "deferred" &&
                !deferred.cockpits[0].normals && !deferred.cockpits[0].materials,
            "A valid cockpit binding was not registered for its model");
    // The first pack listed with a cockpit for a model wins, as for models.
    write_pack("cockpit_first", Json::array({cockpit}));
    write_pack("cockpit_second", Json::array({cockpit}));
    sdlfe::CoreCriticalAssets cockpit_order;
    log.clear();
    register_selected_pack_visuals(directory.string(), {"cockpit_first", "cockpit_second"}, {},
                                   cockpit_order, log);
    require(cockpit_order.cockpits.size() == 1 &&
                cockpit_order.cockpits[0].pack_source->pack == "cockpit_first" &&
                log_count(log, "cockpit skipped; first selection from cockpit_first wins") == 1,
            "A second cockpit for the same model was not skipped");
    // A pack with only a cockpit still asks for the Core Critical assets path.
    require(!cockpit_order.empty() && cockpit_order.models.empty(),
            "A cockpit-only pack left the prepared assets empty");
    model.erase("needs_gameplay");
    model["options"] = {{"headlights", Json::object()}};
    write_pack("options", Json::array({model}));
    log.clear();
    register_selected_pack_visuals(directory.string(), {"options"}, {}, deferred, log);
    require(log_count(log, "options ignored") == 1, "Model options were silently ignored");
    model.erase("options");
    // A broken cockpit binding is dropped with its reason logged; the pack's
    // model is still registered (contract 4, Cockpits).
    auto cockpit_with_lod = cockpit;
    cockpit_with_lod["lod"] = 0;
    write_pack("dropped", Json::array({cockpit_with_lod, model}));
    sdlfe::CoreCriticalAssets dropped;
    log.clear();
    register_selected_pack_visuals(directory.string(), {"dropped"}, {}, dropped, log);
    require(dropped.models.size() == 1 && dropped.cockpits.empty() &&
                log_count(log, "cockpit dropped: visual-field-forbidden") == 1 &&
                log_count(log, "not handled here yet") == 0,
            "A broken cockpit binding was not dropped alone with its reason");

    check_pack_cockpit_loads(write_pack, payloads, directory, model);

    auto noisy = write_pack("noisy", Json::array());
    for (int index = 0; index < 100; ++index)
        noisy["unexpected" + std::to_string(index)] = true;
    std::ofstream(directory / "noisy/pack.json") << noisy.dump();
    sdlfe::CoreCriticalAssets noisy_options;
    log.clear();
    register_selected_pack_visuals(directory.string(), {"noisy"}, {}, noisy_options, log);
    require(noisy_options.empty() && log.size() == 1 &&
                log_count(log, "further manifest problems") == 1,
            "An invalid manifest could flood startup diagnostics");

    // Each broken source must leave the next healthy pack available.
    for (const std::string fault : {"missing", "unreadable", "invalid", "file-missing",
                                    "undeclared", "outside", "oversize", "symlink"}) {
        auto document = write_pack("broken", Json::array({model}));
        if (fault == "missing")
            fs::remove_all(directory / "broken");
        if (fault == "unreadable") {
            fs::remove(directory / "broken/pack.json");
            fs::create_directory(directory / "broken/pack.json");
        }
        if (fault == "invalid")
            std::ofstream(directory / "broken/pack.json") << "{";
        if (fault == "file-missing")
            fs::remove(directory / "broken/model.mesh");
        if (fault == "undeclared")
            document["files"].erase("model.mesh");
        if (fault == "outside")
            document["visuals"][0]["files"]["mesh"] = "../first/model.mesh";
        if (fault == "oversize") {
            fs::resize_file(directory / "broken/model.mesh", 512ULL * 1024 * 1024 + 1);
            document["files"]["model.mesh"]["bytes"] = 512ULL * 1024 * 1024 + 1;
        }
        if (fault == "symlink") {
            fs::remove(directory / "broken/model.mesh");
            // Directory junctions are tested below even on Windows accounts
            // without symbolic-link privileges.
            std::error_code error;
            fs::create_symlink(directory / "first/model.mesh", directory / "broken/model.mesh",
                               error);
#if defined(_WIN32)
            if (error) {
                std::ofstream(directory / "broken/model.mesh", std::ios::binary) << mesh_bytes;
                make_visual_test_file_reparse(directory / "broken/model.mesh");
            }
#else
            require(!error, "Cannot create required file-link fixture");
#endif
        }
        if (fault == "undeclared" || fault == "outside" || fault == "oversize")
            std::ofstream(directory / "broken/pack.json") << document.dump();
        sdlfe::CoreCriticalAssets fallback;
        reset_catalog();
        log.clear();
        register_selected_pack_visuals(directory.string(), {"broken", "second"}, {}, fallback, log);
        require(fallback.models.size() == 1 &&
                    fallback.models.front().mesh == path("second", "model.mesh") &&
                    log_count(log, "broken") >= 1,
                "Broken pack hid a healthy pack or had no diagnostic");
        if (fault == "symlink")
            require(!log.empty() && log.front().rfind("path-unsafe:", 0) == 0,
                    "File link fixture degraded to a missing-file test");
        fs::remove_all(directory / "broken");
    }
    sdlfe::CoreCriticalAssets missing_library;
    log.clear();
    register_selected_pack_visuals("", {"first"}, {}, missing_library, log);
    require(missing_library.empty() && log.empty(),
            "No library enabled visuals or looked for selection state");
    std::vector<std::string> too_many;
    for (int index = 0; index < 129; ++index)
        too_many.push_back("missing" + std::to_string(index));
    register_selected_pack_visuals(directory.string(), too_many, {}, missing_library, log);
    require(log_count(log, "pack count exceeds 128") == 1, "Requested pack count was unbounded");
    sdlfe::CoreCriticalAssets unsafe;
    log.clear();
    register_selected_pack_visuals(directory.string(), {"../first", "C:/first"}, {}, unsafe, log);
    require(unsafe.models.empty() && log.size() == 2, "Invalid selection lines enabled a pack");

    write_pack("corrupt", Json::array({model}));
    sdlfe::CoreCriticalAssets corrupt;
    register_selected_pack_visuals(directory.string(), {"corrupt"}, {}, corrupt, log);
    std::ofstream(directory / "corrupt/model.mesh", std::ios::binary)
        << std::string(mesh_bytes.size(), '?');
    cc_mw3_re::PreparedModels failed_model(corrupt, corrupt.materials);
    require(failed_model.empty(), "Corrupt pack model stopped startup or drew invalid data");
    fs::remove(directory / "corrupt/model.mesh");
    cc_mw3_re::PreparedModels deleted_model(corrupt, corrupt.materials);
    require(deleted_model.empty(), "Deleted pack payload stopped startup");

#if defined(_WIN32)
    write_pack("late", Json::array({model}));
    sdlfe::CoreCriticalAssets late;
    register_selected_pack_visuals(directory.string(), {"late"}, {}, late, log);
    fs::rename(directory / "late", directory / "late-real");
    make_visual_test_junction(directory / "late", directory / "late-real");
    cc_mw3_re::PreparedModels linked_model(late, late.materials);
    require(linked_model.empty(), "A junction inserted after registration was followed");
    log.clear();
    sdlfe::CoreCriticalAssets linked_pack;
    register_selected_pack_visuals(directory.string(), {"late", "second"}, {}, linked_pack, log);
    require(linked_pack.models.size() == 1 && log_count(log, "link") >= 1,
            "Pack root junction was followed or hid another pack");
    make_visual_test_junction(directory / "alias-library", directory);
    sdlfe::CoreCriticalAssets linked_library;
    log.clear();
    register_selected_pack_visuals((directory / "alias-library").string(), {"first"}, {}, linked_library,
                          log);
    // Remove the self-referential alias before any assertion can unwind cleanup.
    fs::remove(directory / "alias-library");
    require(linked_library.empty() && log == std::vector<std::string>{
                "mod-unreadable: Pack visuals: the pack library cannot be inspected; "
                "no pack visuals selected"},
            "Linked library root was followed or changed its fixed diagnostic");
#endif

    // Existing PR 653 fixtures exercise full Mech Lab definitions for variants
    // with a shared base model; the catalogue populated here is that same table.
    std::puts("Pack visuals: registration equivalence, draw, order, gating, fallback and path "
              "checks passed");
}
