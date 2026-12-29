#pragma once

#include <span>
#include <string>

#include "modules/editor_shell/shell_widgets.hpp"

namespace mosaic::editor {

class Recovery;
class UnsavedChanges;

/// A modal card with a title that slides in and fades out, `width` wide at a UI scale of 1. Call
/// every frame, outside any window, and EndCard when it returns true.
[[nodiscard]] bool BeginCard(const ShellContext &context, const char *popup, bool wanted,
                             const std::string &title, f32 width = 420.0f);
/// `close` once the card is no longer wanted.
void EndCard(bool close);

/// Asks whether to save while an action waits for the answer. Call every frame, outside any window.
void DrawUnsavedDialog(const ShellContext &context, UnsavedChanges &unsaved);

/// Offers what a crashed run left, unless something else is `busy` asking. The same rules apply.
void DrawRecoveryDialog(const ShellContext &context, Recovery &recovery, bool busy);

/// Asks for the name of a workspace while `open`. Returns true once the user has given one; `name`
/// is a buffer that ends with 0.
[[nodiscard]] bool DrawNameDialog(const ShellContext &context, bool &open, std::span<char> name);

} // namespace mosaic::editor
