#pragma once

// CPU / memory / processor info: see engine/common/platform/HardwareInfo.h
// (nimbus::platform::cpu_info / memory_info / processor_count).
// OS / package identity, locale, patch URL and tick count: see
// engine/common/platform/PlatformInfo.h.

// 其它
class tTVPScreen
{
public:
    static int GetWidth();
    static int GetHeight();
    static int GetDesktopLeft();
    static int GetDesktopTop();
    static int GetDesktopWidth();
    static int GetDesktopHeight();
};

// 衍生UI：原生 dialog / 输入框统一使用 engine/common/platform 的接口
// （platform/Dialog.h、platform/InputBox.h）。

// 日志管理
void TVPConsoleLog(const tjs_char* format, ...);

// 其它
void TVPShowIME(int x, int y, int w, int h);
void TVPHideIME();
//
void TVPAbortApplication(int code);
//
void TVPInvokeMenu(int x, int y, void* _menu = NULL);
