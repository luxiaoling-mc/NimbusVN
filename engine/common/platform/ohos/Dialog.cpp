// OHOS dialog backend (native ArkTS dialogs are not reachable from native C++).
#include "platform/Dialog.h"

namespace nimbus::platform {

void set_interactive_dialogs_enabled(bool /*enabled*/) {}

int show_message_box(const std::string& /*text*/, const std::string& /*caption*/,
                     const std::vector<std::string>& /*buttons*/,
                     MessageBoxLevel /*level*/, void* /*parent_window*/) {
    return 0;
}

std::string show_file_selector(const std::string& /*title*/, const std::string& /*filename*/,
                               const std::string& /*initial_dir*/, bool /*save*/) {
    return {};
}

std::string show_directory_selector(const std::string& /*title*/,
                                    const std::string& /*initial_dir*/,
                                    const std::string& /*root_dir*/) {
    return {};
}

} // namespace nimbus::platform
