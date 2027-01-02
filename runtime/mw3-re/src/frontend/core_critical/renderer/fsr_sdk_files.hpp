#pragma once
// Safe loading of AMD's signed FidelityFX DLLs, shared by the FSR probe and the FSR upscaler.
// The DLLs come from a local copy of the SDK and are never part of this repository.
#if defined(_WIN32)

#include <windows.h>

#include <softpub.h>
#include <wintrust.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

namespace mw34::fsr {

// path.string() throws for a folder name outside the system's code page, which would hide the
// real reason in these messages.
inline std::string path_text(const std::filesystem::path &path) {
    const auto text = path.u8string(); // its type differs between C++17 and C++20
    return {text.begin(), text.end()};
}

class SdkFileGuard {
  public:
    explicit SdkFileGuard(const std::filesystem::path &path) {
        handle_ = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle_ == INVALID_HANDLE_VALUE) {
            const DWORD error = GetLastError();
            throw std::runtime_error("Cannot lock FSR SDK file: " + path_text(path) +
                                     " error=" + std::to_string(error));
        }
    }

    SdkFileGuard(const SdkFileGuard &) = delete;
    SdkFileGuard &operator=(const SdkFileGuard &) = delete;

    ~SdkFileGuard() {
        if (handle_ != INVALID_HANDLE_VALUE)
            CloseHandle(handle_);
    }

  private:
    HANDLE handle_{INVALID_HANDLE_VALUE};
};

inline std::string fsr_hex_status(LONG status) {
    char text[16]{};
    std::snprintf(text, sizeof(text), "0x%08lx", static_cast<unsigned long>(status));
    return text;
}

inline void verify_sdk_signature(const std::filesystem::path &dll_path) {
    WINTRUST_FILE_INFO file{};
    file.cbStruct = sizeof(file);
    file.pcwszFilePath = dll_path.c_str();
    WINTRUST_DATA trust{};
    trust.cbStruct = sizeof(trust);
    trust.dwUIChoice = WTD_UI_NONE;
    trust.fdwRevocationChecks = WTD_REVOKE_WHOLECHAIN;
    trust.dwUnionChoice = WTD_CHOICE_FILE;
    trust.pFile = &file;
    trust.dwStateAction = WTD_STATEACTION_VERIFY;
    // Revocation is checked for the whole certificate chain. Provider flags stay zero, so
    // Windows decides by its own policy whether that check may use the network.
    GUID policy = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    // INVALID_HANDLE_VALUE tells the trust provider that this caller has no interactive user.
    const LONG status = WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &policy, &trust);
    trust.dwStateAction = WTD_STATEACTION_CLOSE;
    const LONG close_status =
        WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &policy, &trust);
    if (status != ERROR_SUCCESS)
        throw std::runtime_error("SDK signature verification failed: " + path_text(dll_path) +
                                 " status=" + fsr_hex_status(status));
    if (close_status != ERROR_SUCCESS)
        throw std::runtime_error("SDK signature state close failed: " + path_text(dll_path) +
                                 " status=" + fsr_hex_status(close_status));
}

inline std::filesystem::path verify_loaded_sdk_module(HMODULE module,
                                                      const std::filesystem::path &expected_path) {
    if (!module)
        throw std::runtime_error("FSR SDK module mismatch: loaded=<not loaded> expected=" +
                                 path_text(expected_path));
    std::vector<wchar_t> filename(32768);
    const DWORD length =
        GetModuleFileNameW(module, filename.data(), static_cast<DWORD>(filename.size()));
    if (!length || length >= filename.size()) {
        const DWORD error = GetLastError();
        throw std::runtime_error(
            "Cannot locate FSR SDK module: loaded=<path unavailable> expected=" +
            path_text(expected_path) + " error=" + std::to_string(error));
    }
    const std::filesystem::path loaded_path(std::wstring(filename.data(), length));
    std::error_code error;
    const bool same_file = std::filesystem::equivalent(loaded_path, expected_path, error);
    if (error || !same_file)
        throw std::runtime_error("FSR SDK module mismatch: loaded=" + path_text(loaded_path) +
                                 " expected=" + path_text(expected_path));
    return loaded_path;
}

inline std::filesystem::path executable_folder() {
    std::vector<wchar_t> executable(32768);
    const DWORD length =
        GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (!length || length >= executable.size()) {
        const DWORD error = GetLastError();
        throw std::runtime_error("Cannot locate FSR host executable: error=" +
                                 std::to_string(error));
    }
    return std::filesystem::path(std::wstring(executable.data(), length)).parent_path();
}

inline void reject_stray_sdk_dlls() {
    for (const auto &entry : std::filesystem::directory_iterator(executable_folder())) {
        auto name = entry.path().filename().wstring();
        std::transform(name.begin(), name.end(), name.begin(), [](wchar_t letter) {
            return letter >= L'A' && letter <= L'Z' ? wchar_t(letter + (L'a' - L'A')) : letter;
        });
        // Fail before any unchecked code is loaded: the SDK loader can search beside the
        // executable before consulting the selected SDK folder.
        if (name.starts_with(L"amd_fidelityfx_") && name.ends_with(L".dll"))
            throw std::runtime_error("Unchecked SDK DLL beside executable: " +
                                     path_text(entry.path()));
    }
}

} // namespace mw34::fsr

#endif
