// OHOS input-box backend (ArkTS promptAction is not reachable from native C++).
#include "platform/InputBox.h"

namespace nimbus::platform {

int show_input_box(std::string& /*text*/, const std::string& /*caption*/,
                   const std::string& /*prompt*/,
                   const std::vector<std::string>& /*buttons*/) {
    return 0;
}

bool input_query(const std::string& /*title*/, const std::string& /*prompt*/,
                 std::string& /*value*/) {
    return true;
}

} // namespace nimbus::platform
