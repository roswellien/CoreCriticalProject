#include "upgrades/mods/mech_donor_export.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <map>
#include <nlohmann-json/json.hpp>
#include <stdexcept>
#include <string>
#include <vector>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "upgrades/mods/content_io.h"

namespace mech3 {
namespace {
namespace fs = std::filesystem;

// Native readers retain their ordinary diagnostics, but only the result belongs
// on the authoring command's stdout. Restore the descriptor on every exit.
struct ReaderDiagnostics {
    int saved = -1;
    ReaderDiagnostics() {
        std::fflush(stdout);
#if defined(_WIN32)
        saved = _dup(_fileno(stdout));
        const int status = saved < 0 ? -1 : _dup2(_fileno(stderr), _fileno(stdout));
#else
        saved = dup(fileno(stdout));
        const int status = saved < 0 ? -1 : dup2(fileno(stderr), fileno(stdout));
#endif
        if (status < 0) throw std::runtime_error("cannot isolate native reader diagnostics");
    }
    ~ReaderDiagnostics() {
        std::fflush(stdout);
#if defined(_WIN32)
        _dup2(saved, _fileno(stdout));
        _close(saved);
#else
        dup2(saved, fileno(stdout));
        close(saved);
#endif
    }
};

fs::path current_executable_path(const char *argv0) {
#if defined(_WIN32)
    std::wstring buffer(260, L'\0');
    while (buffer.size() <= 32768) {
        const DWORD len = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (len == 0) break;
        if (len < buffer.size()) {
            buffer.resize(len);
            return fs::path(buffer);
        }
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || buffer.size() == 32768) break;
        buffer.resize(std::min<size_t>(buffer.size() * 2, 32768));
    }
#elif defined(__linux__)
    std::string buffer(512, '\0');
    while (buffer.size() <= 32768) {
        const ssize_t len = readlink("/proc/self/exe", buffer.data(), buffer.size());
        if (len <= 0) break;
        if (static_cast<size_t>(len) < buffer.size()) {
            buffer.resize(static_cast<size_t>(len));
            return fs::u8path(buffer);
        }
        buffer.resize(buffer.size() * 2);
    }
#endif
    return fs::absolute(fs::u8path(argv0 ? argv0 : ""));
}

std::vector<fs::path> resolve_command_paths(int argc, char **argv) {
    std::vector<fs::path> paths;
    paths.reserve(static_cast<size_t>(argc));
#if defined(_WIN32)
    // Use wide OS arguments for non-ASCII paths regardless of Windows ACP, but
    // only when the process command line matches this argv (so in-process
    // donor_command tests retain their caller-supplied argv).
    using CommandLineToArgvWFn = LPWSTR *(WINAPI *)(LPCWSTR, int *);
    HMODULE shell32 = LoadLibraryW(L"shell32.dll");
    if (shell32) {
        struct ModuleLease {
            HMODULE handle;
            ~ModuleLease() { FreeLibrary(handle); }
        } module_lease{shell32};
        const auto to_argv = reinterpret_cast<CommandLineToArgvWFn>(
            GetProcAddress(shell32, "CommandLineToArgvW"));
        int wargc = 0;
        LPWSTR *wargv = to_argv ? to_argv(GetCommandLineW(), &wargc) : nullptr;
        if (wargv) {
            struct ArgvLease {
                LPWSTR *ptr;
                ~ArgvLease() { LocalFree(ptr); }
            } argv_lease{wargv};
            bool matches = (wargc == argc && wargc >= 2);
            for (int i = 1; matches && i < argc; ++i) {
                const std::string narrow = argv[i] ? argv[i] : "";
                if (i == 1 || narrow.rfind("--", 0) == 0) {
                    const std::wstring wide(wargv[i]);
                    if (wide.size() != narrow.size()) {
                        matches = false;
                        break;
                    }
                    for (size_t k = 0; k < narrow.size(); ++k) {
                        if (wide[k] != static_cast<wchar_t>(static_cast<unsigned char>(narrow[k]))) {
                            matches = false;
                            break;
                        }
                    }
                }
            }
            if (matches) {
                for (int i = 0; i < wargc; ++i) paths.emplace_back(wargv[i]);
                return paths;
            }
        }
    }
#endif
    for (int i = 0; i < argc; ++i) {
        if (i > 0 && i % 2 == 1) paths.emplace_back();
        else paths.push_back(fs::u8path(argv[i] ? argv[i] : ""));
    }
    return paths;
}
} // namespace

int donor_command(int argc, char **argv) {
    if (argc < 2 || !argv || !argv[1]) return -1;
    const std::string mode = argv[1];
    const bool inventory = mode == "--inventory-mech-source";
    const bool exporting = mode == "--export-mech-donor";
    if (!inventory && !exporting) return -1;
    std::string result;
    int status = 0;
    try {
        ReaderDiagnostics diagnostics;
        const auto args = resolve_command_paths(argc, argv);
        std::map<std::string, fs::path> values;
        for (int i = 1; i < argc; i += 2) {
            const std::string key = argv[i] ? argv[i] : "";
            const std::string next_raw = (i + 1 < argc && argv[i + 1]) ? argv[i + 1] : "";
            if ((key != mode && key != "--install" && (inventory || key != "--output")) ||
                i + 1 >= argc || next_raw.rfind("--", 0) == 0 ||
                !values.emplace(key, args[static_cast<size_t>(i + 1)]).second)
                throw std::runtime_error("unknown, duplicate or missing donor argument: " + key);
        }
        if (values.size() != (inventory ? 2u : 3u) || values["--install"].empty() || values[mode].empty())
            throw std::runtime_error("donor command requires its input and --install (and --output for export)");
        const fs::path runtime = current_executable_path(argv[0]);
        if (inventory) {
            std::string install_utf8;
            if (!content_io::utf8(values["--install"], &install_utf8))
                throw std::runtime_error("stock install path cannot be represented as UTF-8");
            result = inventory_mech_source(values[mode], {install_utf8}, runtime);
        } else {
            std::string roster;
            if (!content_io::utf8(values[mode], &roster))
                throw std::runtime_error("donor roster name cannot be represented as UTF-8");
            result = export_mech_donor(roster, values["--install"], values["--output"], runtime);
        }
        if (result.size() > 64 * 1024 * 1024) throw std::runtime_error("native donor JSON result byte limit");
    } catch (const std::exception &error) {
        result = nlohmann::json({{"ok", false}, {"context", inventory ? "inventory-mech-source" : "export-mech-donor"},
                                 {"message", error.what()}, {"failures", nlohmann::json::array({
                                     {{"context", "native donor collection"}, {"reason", error.what()}}})}})
                     .dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
        status = 1;
    }
    std::printf("%s\n", result.c_str());
    return status;
}
} // namespace mech3
