// Win32 platform file helpers (see platform/PlatformFile.h).
#include "platform/PlatformFile.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <string>

namespace nimbus::platform {

namespace {

std::wstring utf8_to_wide(std::string_view text) {
    if (text.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                      nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        out.data(), n);
    return out;
}

} // namespace

uint16_t file_attributes(std::string_view path) {
    const std::wstring wpath = utf8_to_wide(path);
    if (wpath.empty()) return 0xFFFF;
    const DWORD wa = GetFileAttributesW(wpath.c_str());
    if (wa == INVALID_FILE_ATTRIBUTES) return 0xFFFF;
    uint16_t attr = 0;
    if (wa & FILE_ATTRIBUTE_DIRECTORY) attr |= 0x10;
    if (wa & FILE_ATTRIBUTE_READONLY) attr |= 0x01;
    return attr;
}

bool set_file_attributes(std::string_view path, uint16_t attr, uint16_t mask) {
    const std::wstring wpath = utf8_to_wide(path);
    if (wpath.empty()) return false;
    DWORD wa = GetFileAttributesW(wpath.c_str());
    if (wa == INVALID_FILE_ATTRIBUTES) return false;
    if (mask & 0x01) {
        if (attr & 0x01)
            wa |= FILE_ATTRIBUTE_READONLY;
        else
            wa &= ~FILE_ATTRIBUTE_READONLY;
    }
    return SetFileAttributesW(wpath.c_str(), wa) != 0;
}

bool truncate_file(std::string_view path, uint64_t size) {
    const std::wstring wpath = utf8_to_wide(path);
    if (wpath.empty()) return false;
    HANDLE h = CreateFileW(wpath.c_str(), GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER li;
    li.QuadPart = static_cast<LONGLONG>(size);
    const bool ok = SetFilePointerEx(h, li, nullptr, FILE_BEGIN) && SetEndOfFile(h);
    CloseHandle(h);
    return ok;
}

bool set_modification_time(std::string_view path, int64_t unix_secs) {
    const std::wstring wpath = utf8_to_wide(path);
    if (wpath.empty()) return false;
    constexpr int64_t kEpochDiffSecs = 11644473600LL;
    const int64_t secs = unix_secs + kEpochDiffSecs;
    if (secs < 0) return false;
    const uint64_t ticks = static_cast<uint64_t>(secs) * 10000000ULL;
    FILETIME ft;
    ft.dwLowDateTime = static_cast<DWORD>(ticks & 0xFFFFFFFFULL);
    ft.dwHighDateTime = static_cast<DWORD>(ticks >> 32);
    HANDLE h = CreateFileW(wpath.c_str(), FILE_WRITE_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const bool ok = SetFileTime(h, nullptr, nullptr, &ft) != 0;
    CloseHandle(h);
    return ok;
}

} // namespace nimbus::platform
