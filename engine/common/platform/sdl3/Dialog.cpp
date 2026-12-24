// SDL3 implementation of the shared dialog helpers (see Dialog.h).
#include "platform/Dialog.h"

#include <SDL3/SDL_dialog.h>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_log.h>
#include <SDL3/SDL_messagebox.h>
#include <SDL3/SDL_timer.h>

#include <atomic>
#include <mutex>

namespace nimbus::platform {

namespace {

std::atomic<bool> g_interactive_dialogs{true};

SDL_MessageBoxFlags to_sdl_flags(MessageBoxLevel level) {
    switch (level) {
        case MessageBoxLevel::Warning: return SDL_MESSAGEBOX_WARNING;
        case MessageBoxLevel::Error: return SDL_MESSAGEBOX_ERROR;
        case MessageBoxLevel::Info:
        default: return SDL_MESSAGEBOX_INFORMATION;
    }
}

struct SelectorWait {
    std::mutex mu;
    std::string result;
    std::atomic<bool> completed{false};
};

void SDLCALL selector_callback(void* userdata, const char* const* files, int /*filter*/) {
    auto* wait = static_cast<SelectorWait*>(userdata);
    if (!wait) return;
    {
        std::lock_guard<std::mutex> lock(wait->mu);
        if (files && files[0]) wait->result = files[0];
    }
    wait->completed.store(true, std::memory_order_release);
}

std::string wait_for_selector(SelectorWait& wait) {
    while (!wait.completed.load(std::memory_order_acquire)) {
        SDL_PumpEvents();
        SDL_Delay(10);
    }
    std::lock_guard<std::mutex> lock(wait.mu);
    return wait.result;
}

} // namespace

void set_interactive_dialogs_enabled(bool enabled) {
    g_interactive_dialogs.store(enabled, std::memory_order_release);
}

int show_message_box(const std::string& text, const std::string& caption,
                     const std::vector<std::string>& buttons, MessageBoxLevel level,
                     void* parent_window) {
    if (!g_interactive_dialogs.load(std::memory_order_acquire)) {
        SDL_Log("message box suppressed in headless mode [%s]: %s", caption.c_str(),
                text.c_str());
        return 0;
    }
    std::vector<std::string> labels = buttons;
    if (labels.empty()) labels.emplace_back("OK");

    std::vector<SDL_MessageBoxButtonData> sdlButtons(labels.size());
    for (size_t i = 0; i < labels.size(); ++i) {
        SDL_MessageBoxButtonData& btn = sdlButtons[i];
        btn = {};
        btn.buttonID = static_cast<int>(i);
        if (i == 0) btn.flags |= SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT;
        if (i + 1 == labels.size()) btn.flags |= SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT;
        btn.text = labels[i].c_str();
    }

    SDL_MessageBoxData data = {};
    data.flags = to_sdl_flags(level);
    data.window = static_cast<SDL_Window*>(parent_window);
    data.title = caption.c_str();
    data.message = text.c_str();
    data.numbuttons = static_cast<int>(sdlButtons.size());
    data.buttons = sdlButtons.data();
    data.colorScheme = nullptr;

    int buttonid = -1;
    if (!SDL_ShowMessageBox(&data, &buttonid)) {
        SDL_Log("SDL_ShowMessageBox failed: %s", SDL_GetError());
        return -1;
    }
    return buttonid;
}

std::string show_file_selector(const std::string& title, const std::string& filename,
                               const std::string& initial_dir, bool save) {
    if (!g_interactive_dialogs.load(std::memory_order_acquire)) return {};
    const SDL_DialogFileFilter filters[] = {{"All files", "*"}};
    const char* dialog_title = title.empty() ? (save ? "Save File" : "Select File")
                                             : title.c_str();
    (void)dialog_title;
    SelectorWait wait;
    if (save) {
        const char* default_name = filename.empty() ? "untitled" : filename.c_str();
        SDL_ShowSaveFileDialog(selector_callback, &wait, nullptr, filters, 1, default_name);
    } else {
        SDL_ShowOpenFileDialog(selector_callback, &wait, nullptr, filters, 1,
                               initial_dir.empty() ? nullptr : initial_dir.c_str(), false);
    }
    return wait_for_selector(wait);
}

std::string show_directory_selector(const std::string& title, const std::string& initial_dir,
                                    const std::string& root_dir) {
    if (!g_interactive_dialogs.load(std::memory_order_acquire)) return {};
    const char* dialog_title = title.empty() ? "Select Folder" : title.c_str();
    (void)dialog_title;
    SelectorWait wait;
    SDL_ShowOpenFolderDialog(selector_callback, &wait, nullptr,
                             initial_dir.empty() ? nullptr : initial_dir.c_str(), false);
    std::string result = wait_for_selector(wait);
    if (!result.empty() && !root_dir.empty() && result.rfind(root_dir, 0) != 0)
        result.clear();
    return result;
}

} // namespace nimbus::platform
