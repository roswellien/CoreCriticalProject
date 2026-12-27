#pragma once

#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <string>

#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif

namespace check {

// The command-report fixtures and renderer summary fixtures need the real
// logger's output, including any repeat suppression at its call site.
struct CommandCapture {
    std::FILE *stream, *file;
    int original, destination;
    CommandCapture(std::FILE *selected, const std::filesystem::path &path) : stream(selected) {
        std::fflush(stream);
#if defined(_WIN32)
        file = _wfopen(path.c_str(), L"w+b");
        destination = _fileno(stream);
        original = _dup(destination);
        const bool failed = !file || original < 0 || _dup2(_fileno(file), destination) != 0;
#else
        file = std::fopen(path.c_str(), "w+b");
        destination = fileno(stream);
        original = dup(destination);
        const bool failed = !file || original < 0 || dup2(fileno(file), destination) < 0;
#endif
        if (failed) {
#if defined(_WIN32)
            if (original >= 0) _close(original);
#else
            if (original >= 0) close(original);
#endif
            if (file) std::fclose(file);
            throw std::runtime_error("Cannot capture command output.");
        }
    }
    CommandCapture(const CommandCapture &) = delete;
    CommandCapture &operator=(const CommandCapture &) = delete;
    ~CommandCapture() {
        std::fflush(stream);
#if defined(_WIN32)
        _dup2(original, destination);
        _close(original);
#else
        dup2(original, destination);
        close(original);
#endif
        std::fclose(file);
    }
    std::string text() {
        std::fflush(stream);
        std::rewind(file);
        std::string output;
        char buffer[4096];
        for (size_t bytes; (bytes = std::fread(buffer, 1, sizeof buffer, file)) != 0;)
            output.append(buffer, bytes);
        return output;
    }
};

} // namespace check
