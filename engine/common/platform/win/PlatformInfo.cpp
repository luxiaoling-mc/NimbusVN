// Windows OS identity / host utilities (see platform/PlatformInfo.h).
#include "platform/PlatformInfo.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <string>

namespace nimbus::platform {

std::string package_version() {
    return "win32";
}

std::string os_name() {
    HMODULE hMod = GetModuleHandleW(L"ntdll.dll");
    if (hMod) {
        using RtlGetVersionPtr = LONG(NTAPI*)(PRTL_OSVERSIONINFOW);
        auto RtlGetVersion =
            reinterpret_cast<RtlGetVersionPtr>(GetProcAddress(hMod, "RtlGetVersion"));
        if (RtlGetVersion) {
            RTL_OSVERSIONINFOW osvi = {sizeof(osvi)};
            if (RtlGetVersion(&osvi) == 0) {
                if (osvi.dwMajorVersion == 10 && osvi.dwBuildNumber >= 22000)
                    return "Windows 11";
                switch (osvi.dwMajorVersion) {
                    case 10:
                        return "Windows 10";
                    case 6:
                        switch (osvi.dwMinorVersion) {
                            case 3:
                                return "Windows 8.1";
                            case 2:
                                return "Windows 8";
                            case 1:
                                return "Windows 7";
                            case 0:
                                return "Windows Vista";
                        }
                        break;
                    case 5:
                        switch (osvi.dwMinorVersion) {
                            case 2:
                                return "Windows XP x64";
                            case 1:
                                return "Windows XP";
                            case 0:
                                return "Windows 2000";
                        }
                        break;
                }
                return "Windows " + std::to_string(osvi.dwMajorVersion) + "." +
                       std::to_string(osvi.dwMinorVersion);
            }
        }
    }

    OSVERSIONINFOW osvi = {sizeof(osvi)};
#pragma warning(push)
#pragma warning(disable : 4996)
    const BOOL ok = GetVersionExW(&osvi);
#pragma warning(pop)
    if (ok) {
        if (osvi.dwMajorVersion == 10 && osvi.dwBuildNumber >= 22000)
            return "Windows 11";
        return "Windows " + std::to_string(osvi.dwMajorVersion) + "." +
               std::to_string(osvi.dwMinorVersion);
    }
    return "Windows";
}

void relinquish_cpu() {
    Sleep(0);
}

} // namespace nimbus::platform
