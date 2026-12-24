#include "tjsCommHead.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "tjsError.h"
#include "tjsDebug.h"

#include "TVPApplication.h"
#include "TVPSystem.h"
#include "TVPDebug.h"
#include "TVPMsg.h"
#include "TVPScript.h"
#include "TVPPlugin.h"

#include "Exception.h"
#include "SystemControl.h"
#include "TVPWaveManager.h"
#include "GraphicsLoadThread.h"
#include "Platform.h"
#include "platform/PlatformInfo.h"
#include "platform/HardwareInfo.h"
#include "platform/Dialog.h"
#include "PlatformView.h"
#include "RenderManager.h"
#include "WindowManager.h"
#include "TVPEvent.h"
#include "TVPCompositor.h"

#include "TVPStorage.h"
#include "TVPColor.h"
#include "TVPFont.h"
#include "TVPTimer.h"

#include "platform/PlatformHost.h"
#include "PlatformAutoTest.h"
#include "TVPSettings.h"
#include "TVPWindow.h"
#include "backend/SWRenderBackend.h"
#ifdef _KRKR_USE_OPENGL
#ifdef _KRKR_GL
#include "glad/glad.h"
#endif
#include "backend/GLRenderBackend.h"
#endif
#ifdef _KRKR_USE_VULKAN
#include "backend/VulkanRenderBackend.h"
#endif

tTVPApplication* Application = NULL;

void TVPAbortApplication(int code)
{
    std::exit(code);
}
static tTJSCriticalSection _NoMemCallBackCS;
static void* _reservedMem = malloc(1024 * 1024 * 4); // 4M reserved mem

ttstr TVPGetErrorDialogTitle()
{
    const ttstr& title = TVPGetWindowTitle();
    if (title.IsEmpty())
    {
        return nimbus::platform::package_version() + " Error";
    }
    else
    {
        return ttstr(nimbus::platform::package_version()) + " " + title;
    }
}

void TVPOnError();
void TVPLockSoundMixer();
void TVPUnlockSoundMixer();

static bool _warnLowMem = true;
void TVPCheckMemory()
{
#if defined(_DEBUG)
    if (_warnLowMem)
    {
        tjs_int freeMem = nimbus::platform::system_free_memory_mb();
        if (freeMem < 24)
        {
            char buf[256];
            sprintf(buf,
                    "Insufficient memory (%dMB available)\nYou can diable this notice in global "
                    "preference.",
                    freeMem);
            const char* btn = "OK";
            nimbus::platform::show_message_box(buf, "No Memory Warning", {btn});
            _warnLowMem = false;
        }
    }
#endif
}

tTVPApplication::tTVPApplication()
  : tarminate_(false),
    image_load_thread_(NULL),
    has_map_report_process_(false)
{
}
tTVPApplication::~tTVPApplication()
{
    delete image_load_thread_;
}

bool tTVPApplication::StartApplication()
{
    TVPTerminated = false;
    TVPTerminateOnWindowClose = true;
    TVPTerminateOnNoWindowStartup = true;
    TVPTerminateCode = 0;

    // try starting the program!
    try
    {
        TVPResetTimerSystem();
        TVPInitScriptEngine();
        TVPInitFontNames();

        // banner
        TVPAddImportantLog(
            TVPFormatMessage(TVPProgramStartedOn, ttstr(nimbus::platform::os_name()), ttstr(nimbus::platform::platform_name())));

        // TVPInitializeBaseSystems
        TVPInitializeBaseSystems();

        image_load_thread_ = new tTVPAsyncImageLoader();

        TVPLoadPluigins(); // load plugin module *.tpm
        TVPSystemInit();

        TVPSetWindowTitle(TVPKirikiri.operator const tjs_char*());
        TVPSystemControl = new tTVPSystemControl();

        // start image load thread
        image_load_thread_->Resume();

        TVPInitializeStartupScript();
    }
    catch (const EAbort&)
    {
        // nothing to do
    }

    return true;
}

bool tTVPApplication::Run()
{
    try
    {
        if (TVPTerminated)
            return false;
        ProcessMessages();
        if (TVPSystemControl)
            TVPSystemControl->SystemWatchTimerTimer();
    }
    catch (const EAbort&)
    {
        // nothing to do
    }
    iTVPTexture2D::RecycleProcess();
    return true;
}

void tTVPApplication::ProcessMessages()
{
    std::vector<std::tuple<void*, int, tMsg>> lstUserMsg;
    {
        tTJSCSH cs(m_msgQueueLock);
        m_lstUserMsg.swap(lstUserMsg);
    }
    for (std::tuple<void*, int, tMsg>& it : lstUserMsg)
    {
        std::get<2>(it)();
    }
    TVPTimer::ProgressAllTimer();
}

void tTVPApplication::Terminate()
{
    tarminate_ = true;
    TVPTerminated = true;
}

void tTVPApplication::PostUserMessage(const std::function<void()>& func, void* host, int msg)
{
    tTJSCSH cs(m_msgQueueLock);
    m_lstUserMsg.emplace_back(host, msg, func);
}

void tTVPApplication::FilterUserMessage(
    const std::function<void(std::vector<std::tuple<void*, int, tMsg>>&)>& func)
{
    tTJSCSH cs(m_msgQueueLock);
    func(m_lstUserMsg);
}

void tTVPApplication::OnExit()
{
    TVPSystemUninit();
    TVPUnloadPlugins();

    delete image_load_thread_;
    image_load_thread_ = NULL;
    TVPDeliverCompactEvent(TVP_COMPACT_LEVEL_MAX);

    if (TVPSystemControl)
        delete TVPSystemControl;
    TVPSystemControl = NULL;
    TVPClearRegisterData();
    TVPUninitScriptEngine();
    TVPClearAllAutoPath();
    TVPClearAllWindows();
    krkr::TVPClearAllTexture();
    iTVPTexture2D::RecycleProcess();
}

void tTVPApplication::LoadImageRequest(class iTJSDispatch2* owner,
                                       class tTJSNI_Bitmap* bmp,
                                       const ttstr& name)
{
    if (image_load_thread_)
    {
        image_load_thread_->LoadRequest(owner, bmp, name);
    }
}

void tTVPApplication::RegisterActiveEvent(
    void* host, const std::function<void(void*, eTVPActiveEvent)>& func /*empty = unregister*/)
{
    if (func)
        m_activeEvents.emplace(host, func);
    else
        m_activeEvents.erase(host);
}


// ---------------------------------------------------------------------------
// Platform host adapter + platform hooks.
// PlatformHost owns window/events/touch/loop/renderer backend; the App only
// parses args, initializes TVP, forwards neutral events and drives frames.
// ---------------------------------------------------------------------------
using namespace nimbus::platform;

// 按后端名向宿主申请窗口（尺寸来自 TVPSettings，-window=WxH 可配置）
static bool TVPCreateWindowForBackend(const std::string& renderer, bool recreate)
{
    if (renderer == "vulkan")
    {
#ifdef _KRKR_USE_VULKAN
        if (!host_vulkan_load())
        {
            TVPConsoleLog("Vulkan loader unavailable: %s", host_last_error());
            return false;
        }
#endif
    }
    WindowOptions opts;
    opts.title = "TVP Engine";
    opts.width = TVPSettings.window_width;
    opts.height = TVPSettings.window_height;
    opts.resizable = true;
    opts.hidden = krkr::TVPAutoTestOffscreen();
    opts.opengl = renderer == "opengl";
    opts.vulkan = renderer == "vulkan";
    const bool ok = recreate ? host_recreate_window(opts) : host_create_window(opts);
    if (!ok) TVPConsoleLog("Failed to create window for renderer %s", renderer.c_str());
    return ok;
}

// 初始化所选渲染后端（GL 上下文 / Vulkan 设备 / 宿主 2D 渲染）
static bool TVPInitRenderBackend()
{
    if (!host_window()) return false;
    if (false) { }
#ifdef _KRKR_USE_OPENGL
    if (TVPSettings.renderer == "opengl")
    {
#ifdef _KRKR_GL
        const int major = 3, minor = 3;
        const bool es = false;
#elif defined(_KRKR_GLES)
        const int major = 3, minor = 0;
        const bool es = true;
#else
        const int major = 3, minor = 0;
        const bool es = false;
#endif
        if (!host_gl_create_context(major, minor, es))
        {
            TVPConsoleLog("Failed to create GL context: %s", host_last_error());
            return false;
        }
#if defined(_KRKR_GL)
        if (!gladLoadGLLoader((GLADloadproc)host_gl_get_proc))
        {
            TVPConsoleLog("Failed to initialize GLAD");
            return false;
        }
#endif
        host_gl_make_current();
        host_gl_set_swap_interval(TVPSettings.vsync);
        krkr::TVPSetRenderBackend(new krkr::GLRenderBackend());
        krkr::fetchGLInfo();
    }
#endif
#ifdef _KRKR_USE_VULKAN
    else if (TVPSettings.renderer == "vulkan")
    {
        uint32_t extensionCount = 0;
        const char* const* extensionNames = host_vulkan_instance_extensions(&extensionCount);
        if (!extensionNames)
        {
            TVPConsoleLog("Vulkan instance extensions unavailable: %s", host_last_error());
            return false;
        }
        std::vector<const char*> extensions(extensionNames, extensionNames + extensionCount);
        VkApplicationInfo appInfo{};
        appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        appInfo.pApplicationName = "krkr";
        appInfo.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
        appInfo.pEngineName = "krkr";
        appInfo.engineVersion = VK_MAKE_VERSION(1, 0, 0);
        appInfo.apiVersion = VK_API_VERSION_1_0;
        VkInstanceCreateInfo createInfo{};
        createInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        createInfo.pApplicationInfo = &appInfo;
        createInfo.enabledExtensionCount = (uint32_t)extensions.size();
        createInfo.ppEnabledExtensionNames = extensions.data();
        VkInstance instance_ = VK_NULL_HANDLE;
        VkResult result = vkCreateInstance(&createInfo, nullptr, &instance_);
        if (result != VK_SUCCESS)
        {
            TVPConsoleLog("Vulkan instance creation failed: %d (driver may be unavailable)",
                          (int)result);
            return false;
        }
        uint64_t surface_handle = 0;
        if (!host_vulkan_create_surface(instance_, &surface_handle))
        {
            TVPConsoleLog("Vulkan surface creation failed: %s", host_last_error());
            return false;
        }
        VkSurfaceKHR surface_ = VK_NULL_HANDLE;
        std::memcpy(&surface_, &surface_handle,
                    sizeof(surface_) < sizeof(surface_handle) ? sizeof(surface_)
                                                              : sizeof(surface_handle));
        krkr::iTVPRenderBackend* backend =
            krkr::CreateVulkanRenderBackend(instance_, surface_);
        if (!backend)
        {
            TVPConsoleLog("Failed to initialize Vulkan backend");
            return false;
        }
        krkr::TVPSetRenderBackend(backend);
    }
#endif
    else
    {
        if (!host_renderer_ready())
        {
            TVPConsoleLog("Failed to create 2D renderer: %s", host_last_error());
            return false;
        }
        host_renderer_set_vsync(TVPSettings.vsync != 0);
        TVPConsoleLog("SWRender Backend: %s", host_renderer_name());
        krkr::TVPSetRenderBackend(new krkr::SWRenderBackend());
    }
    return true;
}

static HostResult KrkrIterate();

static HostResult KrkrParseArgs(int argc, char* argv[], HostOptions& host,
                                WindowOptions& window)
{
    if (argc < 2)
    {
        fprintf(stderr, "krkr: at least two parameters are required.\n");
        return HostResult::Failure;
    }
    if (!TVPParseArguments(argc, argv)) return HostResult::Failure;

    krkr::TVPAutoTestSetup();
    if (krkr::TVPAutoTestSilent()) host.dummy_audio = true;

    host.init_video = true;
    host.init_audio = true;
    host.touch_gestures = true;
    window.title = "TVP Engine";
    window.width = TVPSettings.window_width;
    window.height = TVPSettings.window_height;
    window.resizable = true;
    window.hidden = krkr::TVPAutoTestOffscreen();
    window.opengl = TVPSettings.renderer == "opengl";
    window.vulkan = TVPSettings.renderer == "vulkan";
    return HostResult::Continue;
}

static HostResult KrkrInit()
{
    if (!TVPCreateWindowForBackend(TVPSettings.renderer, false))
    {
        TVPConsoleLog("Window creation failed for renderer %s, falling back to software.",
                      TVPSettings.renderer.c_str());
        TVPSettings.renderer = "software";
        if (!TVPCreateWindowForBackend(TVPSettings.renderer, false))
            return HostResult::Failure;
    }
    if (!TVPInitRenderBackend())
    {
        TVPConsoleLog("Render backend '%s' init failed, falling back to software.",
                      TVPSettings.renderer.c_str());
        krkr::TVPShutdownRenderBackend();
        host_gl_destroy_context();
        TVPSettings.renderer = "software";
        if (!TVPCreateWindowForBackend(TVPSettings.renderer, true) || !TVPInitRenderBackend())
            return HostResult::Failure;
    }

    host_hide_window();

    Application = new tTVPApplication;
    if (!::Application->StartApplication())
    {
        fprintf(stderr, "krkr: game start failed.\n");
        return HostResult::Failure;
    }

    krkr::TVPAutoTestRunHarness();

    if (!krkr::TVPAutoTestOffscreen()) host_show_window();

    KrkrIterate();
    return HostResult::Continue;
}

static HostResult KrkrEvent(const HostEvent& event)
{
    switch (event.type)
    {
        case HostEvent::Type::Quit:
        {
            TVPWindow* tmpwind = TVPGetActiveWindow();
            if (tmpwind) tmpwind->Close();
            break;
        }
        case HostEvent::Type::KeyDown:
        {
            if (event.key == HostKey::F1)
            {
                int x = 0, y = 0;
                host_get_window_position(&x, &y);
                TVPInvokeMenu(x, y);
                break;
            }
            krkr::KRKR_Trig_KeyDown(static_cast<int>(event.key));
            break;
        }
        case HostEvent::Type::KeyUp:
            krkr::KRKR_Trig_KeyUp(static_cast<int>(event.key));
            break;
        case HostEvent::Type::TextInput:
            krkr::KRKR_Trig_TextInput(event.text);
            break;
        case HostEvent::Type::MouseMove:
            krkr::KRKR_Trig_MouseMove(event.x, event.y);
            break;
        case HostEvent::Type::MouseButtonDown:
        case HostEvent::Type::MouseButtonUp:
        {
            tTVPMouseButton button = mbX1;
            if (event.button == 1) button = mbLeft;
            else if (event.button == 2) button = mbMiddle;
            else if (event.button == 3) button = mbRight;
            if (button == mbX1) break;
            if (event.type == HostEvent::Type::MouseButtonDown)
                krkr::KRKR_Trig_MouseDown(button, event.x, event.y);
            else
                krkr::KRKR_Trig_MouseUp(button, event.x, event.y, event.click);
            break;
        }
        case HostEvent::Type::MouseWheel:
            krkr::KRKR_Trig_MouseScroll(event.wheel_x, event.wheel_y, event.x, event.y);
            break;
        case HostEvent::Type::Menu:
            TVPInvokeMenu(static_cast<int>(event.x), static_cast<int>(event.y));
            break;
        default:
            break;
    }
    return HostResult::Continue;
}

static HostResult KrkrIterate()
{
    int rw = 1280, rh = 720;
    host_get_window_size(&rw, &rh);
    krkr::TVPBeginFrame(rw, rh);
    bool running = true;
    if (::Application && !::Application->Run()) running = false;
    krkr::TVPRenderOnce(rw, rh);
    if (!running) return HostResult::Success;
    if (krkr::TVPAutoTestActive())
    {
        krkr::TVPAutoTestNoteFrame();
        const tjs_uint64 budget = krkr::TVPAutoTestFrameBudget();
        if (budget && krkr::TVPAutoTestFrameCount() >= budget)
            return HostResult::Success;
    }
    return HostResult::Continue;
}

static void KrkrQuit(HostResult result)
{
    (void)result;
    const char* dumpPath = krkr::TVPAutoTestDumpPath();
    if (dumpPath && *dumpPath && !krkr::TVPAutoTestSaveFrame(dumpPath))
        fprintf(stderr, "krkr: dump frame '%s' failed: %s\n", dumpPath,
                krkr::TVPAutoTestLastError());

    if (Application)
    {
        ::Application->OnExit();
        delete Application;
        Application = NULL;
    }
    krkr::TVPShutdownRenderBackend();
    host_gl_destroy_context();
#ifdef _KRKR_USE_VULKAN
    if (TVPSettings.renderer == "vulkan") host_vulkan_unload();
#endif
    fprintf(stderr, "krkr: quit successfully\n");
    TVPClearAllArguments();
}

static const EngineAdapter g_krkr_adapter{
    "krkr", &KrkrParseArgs, &KrkrInit, &KrkrEvent, &KrkrIterate, &KrkrQuit, nullptr,
    "-save-dir=", "-render=opengl"};

extern "C" const nimbus::platform::EngineAdapter* nimbus_krkr_adapter()
{
    return &g_krkr_adapter;
}

// ---------------------------------------------------------------------------
// Platform window / rendering hooks
// ---------------------------------------------------------------------------

void TVPSetWindowTitle(const char* title)
{
    const char* override_title = getenv("KRKR_WINDOW_TITLE");
    host_set_title((override_title && *override_title) ? override_title : title);
}

std::string TVPGetWindowTitle() { return host_get_title(); }

void TVPSetWindowFullscreen(bool isFullscreen) { host_set_fullscreen(isFullscreen); }

void TVPGetWindowSize(int* w, int* h) { host_get_window_size(w, h); }

void TVPGetWindowSizeInPixels(int* w, int* h) { host_get_window_size_pixels(w, h); }

void TVPSetWindowSize(int w, int h) { host_set_window_size(w, h); }

int TVPDrawSceneOnce(int interval)
{
    static tjs_uint64 lastTick = nimbus::platform::rough_tick_count_ms();
    tjs_uint64 curTick = nimbus::platform::rough_tick_count_ms();
    int remain = interval - (int)(curTick - lastTick);
    if (remain <= 0)
    {
        KrkrIterate();
        host_pump();
        lastTick = curTick;
        return 0;
    }
    return remain;
}

void TVPShowIME(int x, int y, int w, int h)
{
    (void)x; (void)y; (void)w; (void)h;
    host_show_ime();
}

void TVPHideIME() { host_hide_ime(); }

int TVPConvertKeyCodeToVKCode(int keyCode)
{
#define CASE_KEY(hk, vk) \
    case HostKey::hk: \
        return VK_##vk

    const HostKey tmp = static_cast<HostKey>(keyCode);
    switch (tmp)
    {
        CASE_KEY(Num0, 0);
        CASE_KEY(Num1, 1);
        CASE_KEY(Num2, 2);
        CASE_KEY(Num3, 3);
        CASE_KEY(Num4, 4);
        CASE_KEY(Num5, 5);
        CASE_KEY(Num6, 6);
        CASE_KEY(Num7, 7);
        CASE_KEY(Num8, 8);
        CASE_KEY(Num9, 9);
        CASE_KEY(A, A);
        CASE_KEY(B, B);
        CASE_KEY(C, C);
        CASE_KEY(D, D);
        CASE_KEY(E, E);
        CASE_KEY(F, F);
        CASE_KEY(G, G);
        CASE_KEY(H, H);
        CASE_KEY(I, I);
        CASE_KEY(J, J);
        CASE_KEY(K, K);
        CASE_KEY(L, L);
        CASE_KEY(M, M);
        CASE_KEY(N, N);
        CASE_KEY(O, O);
        CASE_KEY(P, P);
        CASE_KEY(Q, Q);
        CASE_KEY(R, R);
        CASE_KEY(S, S);
        CASE_KEY(T, T);
        CASE_KEY(U, U);
        CASE_KEY(V, V);
        CASE_KEY(W, W);
        CASE_KEY(X, X);
        CASE_KEY(Y, Y);
        CASE_KEY(Z, Z);
        CASE_KEY(F1, F1);
        CASE_KEY(F2, F2);
        CASE_KEY(F3, F3);
        CASE_KEY(F4, F4);
        CASE_KEY(F5, F5);
        CASE_KEY(F6, F6);
        CASE_KEY(F7, F7);
        CASE_KEY(F8, F8);
        CASE_KEY(F9, F9);
        CASE_KEY(F10, F10);
        CASE_KEY(F11, F11);
        CASE_KEY(F12, F12);
        CASE_KEY(Pause, PAUSE);
        CASE_KEY(Escape, ESCAPE);
        CASE_KEY(Cancel, CANCEL);
        CASE_KEY(Insert, INSERT);
        CASE_KEY(Home, HOME);
        CASE_KEY(Delete, DELETE);
        CASE_KEY(End, END);
        CASE_KEY(Space, SPACE);
        case HostKey::PrintScreen:
            return VK_PRINT;
        CASE_KEY(Tab, TAB);
        CASE_KEY(Return, RETURN);
        case HostKey::ScrollLock:
            return VK_SCROLL;
        case HostKey::SysReq:
            return VK_SNAPSHOT;
        case HostKey::Backspace:
            return VK_BACK;
        case HostKey::CapsLock:
            return VK_CAPITAL;
        case HostKey::LeftShift:
        case HostKey::RightShift:
            return VK_SHIFT;
        case HostKey::LeftCtrl:
        case HostKey::RightCtrl:
            return VK_CONTROL;
        case HostKey::LeftAlt:
        case HostKey::RightAlt:
            return VK_MENU;
        case HostKey::Menu:
            return VK_APPS;
        case HostKey::PageUp:
            return VK_PRIOR;
        case HostKey::PageDown:
            return VK_NEXT;
        case HostKey::Left:
            return VK_LEFT;
        case HostKey::Right:
            return VK_RIGHT;
        case HostKey::Up:
            return VK_UP;
        case HostKey::Down:
            return VK_DOWN;
        case HostKey::NumLock:
            return VK_NUMLOCK;
        case HostKey::KpPlus:
            return VK_ADD;
        case HostKey::KpMinus:
            return VK_SUBTRACT;
        case HostKey::KpMultiply:
            return VK_MULTIPLY;
        case HostKey::KpDivide:
            return VK_DIVIDE;
        case HostKey::KpEnter:
            return VK_RETURN;
        case HostKey::Comma:
            return VK_OEM_COMMA;
        case HostKey::Minus:
            return VK_OEM_MINUS;
        case HostKey::Period:
            return VK_OEM_PERIOD;
        case HostKey::Equals:
            return VK_OEM_PLUS;
        case HostKey::Slash:
            return VK_OEM_2;
        case HostKey::Semicolon:
            return VK_OEM_1;
        case HostKey::Backslash:
            return VK_OEM_5;
        case HostKey::LeftBracket:
            return VK_OEM_4;
        case HostKey::RightBracket:
            return VK_OEM_6;
        case HostKey::MediaPlay:
            return VK_PLAY;
        default:
            return 0;
    }
#undef CASE_KEY
}

std::vector<std::string> TVPListAllRenderBackend()
{
    ttstr log(TJS_N("Available Render:"));
    std::vector<std::string> backends;
    const int count = host_render_driver_count();
    for (int i = 0; i < count; i++)
    {
        const char* name = host_render_driver_name(i);
        if (name)
        {
            backends.push_back(name);
            log += " " + ttstr((const char*)name);
        }
    }
    TVPAddImportantLog(log);
    return backends;
}

void TVPCreateTextureBackend(TVPSprite& sp)
{
    sp.texture = host_renderer_create_texture(sp.width, sp.height,
                                             HostTextureAccess::Streaming,
                                             HostTextureFormat::Abgr8);
    host_renderer_set_texture_blend(sp.texture, HostBlendMode::SwWrite);
}

void TVPUpdateTextureBackend(TVPSprite* sp, uint8_t* buff, int width, int height, int pitch)
{
    (void)width; (void)height;
    host_renderer_update_texture(sp->texture, buff, pitch, nullptr);
}

void TVPDestroyTextureBackend(TVPSprite* sp)
{
    host_renderer_destroy_texture(sp->texture);
}

void TVPRenderTextureBackend(TVPSprite* sp, int posX, int posY, int width, int height)
{
    HostRect rect;
    rect.x = (float)posX;
    rect.y = (float)posY;
    rect.w = (float)width;
    rect.h = (float)height;
    host_renderer_draw_texture(sp->texture, nullptr, &rect);
}

bool TVPSoftwareRenderBackendAvailable() { return true; }

void TVPRenderClearBackend()
{
    host_renderer_set_draw_color(0, 0, 0, 0);
    host_renderer_clear();
}

void TVPRenderPresentBackend() { host_renderer_present(); }

void TVPSwapBuffersBackend() { host_gl_swap_buffers(); }

// ---------------------------------------------------------------------------
// Screen / console platform hooks.
// ---------------------------------------------------------------------------
int tTVPScreen::GetWidth()
{
    int w = 0, h = 0;
    host_get_desktop_size(&w, &h);
    return w;
}

int tTVPScreen::GetHeight()
{
    int w = 0, h = 0;
    host_get_desktop_size(&w, &h);
    return h;
}

int tTVPScreen::GetDesktopLeft()
{
    int x = 0, y = 0, w = 0, h = 0;
    return host_get_desktop_usable_bounds(&x, &y, &w, &h) ? x : 0;
}

int tTVPScreen::GetDesktopTop()
{
    int x = 0, y = 0, w = 0, h = 0;
    return host_get_desktop_usable_bounds(&x, &y, &w, &h) ? y : 0;
}

int tTVPScreen::GetDesktopWidth()
{
    int x = 0, y = 0, w = 0, h = 0;
    return host_get_desktop_usable_bounds(&x, &y, &w, &h) ? w : GetWidth();
}

int tTVPScreen::GetDesktopHeight()
{
    int x = 0, y = 0, w = 0, h = 0;
    return host_get_desktop_usable_bounds(&x, &y, &w, &h) ? h : GetHeight();
}

void TVPConsoleLog(const tjs_char* format, ...)
{
    va_list args;
    va_start(args, format);
    vfprintf(stderr, format, args);
    fputc('\n', stderr);
    va_end(args);
}
