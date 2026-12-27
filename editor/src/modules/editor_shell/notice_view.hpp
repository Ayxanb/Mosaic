#pragma once

#include "modules/editor_shell/shell_widgets.hpp"

namespace mosaic::editor {

/// The notices as glass cards in the bottom right corner, the newest at the bottom. Call outside
/// any window.
void DrawNotices(const ShellContext &context);

} // namespace mosaic::editor
