#pragma once

#include "modules/editor_shell/shell_widgets.hpp"

namespace mosaic::editor {

class Recovery;
class UnsavedChanges;

/// Asks whether to save while an action waits for the answer. Call every frame, outside any window.
void DrawUnsavedDialog(const ShellContext &context, UnsavedChanges &unsaved);

/// Offers what a crashed run left, unless something else is `busy` asking. The same rules apply.
void DrawRecoveryDialog(const ShellContext &context, Recovery &recovery, bool busy);

} // namespace mosaic::editor
