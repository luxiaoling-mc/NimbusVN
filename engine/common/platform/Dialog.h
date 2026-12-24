#pragma once
// Shared native dialog helpers (nimbus::platform / SDL3).
// UTF-8 strings in and out; no engine-specific types.
#include <string>
#include <vector>

namespace nimbus::platform {

enum class MessageBoxLevel { Info, Warning, Error };

/// 离屏/静默测试运行：关闭所有交互式对话框，消息框直接返回默认按钮、
/// 文件选择直接返回空，避免阻塞自动测试或弹出可见窗口。
void set_interactive_dialogs_enabled(bool enabled);

/// Native message box. Returns the clicked button index, or -1 on failure.
/// An empty `buttons` list shows a single default button. `parent_window` is
/// an optional native window handle (SDL_Window*) used for modality/centering.
int show_message_box(const std::string& text, const std::string& caption,
                     const std::vector<std::string>& buttons = {},
                     MessageBoxLevel level = MessageBoxLevel::Info,
                     void* parent_window = nullptr);

/// Native file picker (save dialog when `save` is true, open dialog otherwise).
std::string show_file_selector(const std::string& title, const std::string& filename,
                               const std::string& initial_dir, bool save);

/// Native directory picker. When `root_dir` is non-empty, selections outside
/// that prefix are rejected (returns an empty string).
std::string show_directory_selector(const std::string& title, const std::string& initial_dir,
                                    const std::string& root_dir);

} // namespace nimbus::platform
