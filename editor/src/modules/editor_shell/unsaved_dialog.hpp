#pragma once

#include "modules/editor_shell/shell_widgets.hpp"

namespace mosaic::editor {

class UnsavedChanges;

/// Asks whether to save while an action waits for the answer. Call every frame, outside any window.
void DrawUnsavedDialog(const ShellContext &context, UnsavedChanges &unsaved);

} // namespace mosaic::editor
