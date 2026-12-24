#pragma once
// Shared input-box query (nimbus::platform).
#include <string>
#include <vector>

namespace nimbus::platform {

/// Show a modal text input box with custom button labels (buttons[0] = accept,
/// buttons[1] = cancel). Returns 0 when accepted, 1 when cancelled/closed.
int show_input_box(std::string& text, const std::string& caption, const std::string& prompt,
                   const std::vector<std::string>& buttons);

/// Show a modal text input box. On OK, `value` receives the edited text and
/// the function returns true; on cancel/close it returns false and leaves
/// `value` untouched.
bool input_query(const std::string& title, const std::string& prompt, std::string& value);

} // namespace nimbus::platform
