#include "upgrades/mods/mech_donor_export.h"

#include <cstdio>
#include <map>
#include <nlohmann-json/json.hpp>
#include <stdexcept>
#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif

namespace mech3 {
namespace {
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
} // namespace

int donor_command(int argc, char **argv) {
    bool inventory = false, exporting = false;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        inventory |= argument == "--inventory-mech-source";
        exporting |= argument == "--export-mech-donor";
    }
    if (!inventory && !exporting) return -1;
    std::string result;
    int status = 0;
    try {
        ReaderDiagnostics diagnostics;
        if (inventory == exporting) throw std::runtime_error("choose exactly one donor command");
        const std::string mode = inventory ? "--inventory-mech-source" : "--export-mech-donor";
        if (argc < 2 || argv[1] != mode) throw std::runtime_error("donor command must be the first argument");
        std::map<std::string, std::string> values;
        for (int i = 1; i < argc; i += 2) {
            const std::string key = argv[i];
            if ((key != mode && key != "--install" && (inventory || key != "--output")) ||
                i + 1 >= argc || std::string(argv[i + 1]).rfind("--", 0) == 0 ||
                !values.emplace(key, argv[i + 1]).second)
                throw std::runtime_error("unknown, duplicate or missing donor argument: " + key);
        }
        if (values.size() != (inventory ? 2u : 3u) || values["--install"].empty() || values[mode].empty())
            throw std::runtime_error("donor command requires its input and --install (and --output for export)");
        const auto runtime = std::filesystem::absolute(std::filesystem::u8path(argv[0]));
        if (inventory)
            result = inventory_mech_source(std::filesystem::u8path(values[mode]), {values["--install"]}, runtime);
        else
            result = export_mech_donor(values[mode], std::filesystem::u8path(values["--install"]),
                                       std::filesystem::u8path(values["--output"]), runtime);
        if (result.size() > 64 * 1024 * 1024) throw std::runtime_error("native donor JSON result byte limit");
    } catch (const std::exception &error) {
        result = nlohmann::json({{"ok", false}, {"context", inventory ? "inventory-mech-source" : "export-mech-donor"},
                                 {"message", error.what()}, {"failures", nlohmann::json::array({
                                     {{"context", "native donor collection"}, {"reason", error.what()}}})}}).dump();
        status = 1;
    }
    std::printf("%s\n", result.c_str());
    return status;
}
} // namespace mech3
