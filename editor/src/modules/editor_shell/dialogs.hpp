#pragma once

#include <span>

#include "modules/editor_shell/shell_widgets.hpp"

namespace mosaic::editor {

class Recovery;
class UnsavedChanges;

/// Asks whether to save while an action waits for the answer. Call every frame, outside any window.
void DrawUnsavedDialog(const ShellContext &context, UnsavedChanges &unsaved);

/// Offers what a crashed run left, unless something else is `busy` asking. The same rules apply.
void DrawRecoveryDialog(const ShellContext &context, Recovery &recovery, bool busy);

/// Asks for the name of a workspace while `open`. Returns true once the user has given one; `name`
/// is a buffer that ends with 0.
[[nodiscard]] bool DrawNameDialog(const ShellContext &context, bool &open, std::span<char> name);

} // namespace mosaic::editor
