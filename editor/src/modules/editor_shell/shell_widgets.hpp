#pragma once

#include <string>
#include <string_view>

#include <imgui.h>

#include <mosaic/base/defines.hpp>

#include "modules/editor_theme/theme_tokens.hpp"

namespace mosaic {
class App;
} // namespace mosaic

namespace mosaic::editor {

class CommandRegistry;
class Notifications;
class UiRegistry;
struct CommandDesc;
struct PanelDesc;

/// What the parts of the shell draw with. Lives for one frame.
struct ShellContext {
  App &app;
  CommandRegistry &commands;
  UiRegistry &panels;
  Notifications &notices;
  const ThemeTokens &theme;
  f32 scale = 1.0f;

  /// A length of the theme or of the shell, given at a UI scale of 1, in pixels.
  [[nodiscard]] f32 Px(f32 at_scale_one) const noexcept { return at_scale_one * scale; }
};

/// Begins a window without decoration, background or padding of its own.
void BeginBare(const char *name, ImVec2 pos, ImVec2 size, ImVec2 padding, ImGuiWindowFlags flags);

/// Runs a command that exists and is enabled; a failure is posted as an error notice.
void RunCommand(const ShellContext &context, std::string_view id);

/// "Ctrl+K" of a command, empty without a shortcut.
[[nodiscard]] std::string ShortcutText(const CommandDesc *command);

/// The icon and the title of a panel.
[[nodiscard]] std::string PanelLabel(const PanelDesc &panel);

/// A theme color with the style's alpha, so that faded and disabled items fade.
[[nodiscard]] ImU32 Color(const glm::vec4 &color, f32 alpha = 1.0f);

struct ButtonLook {
  bool on = false;     ///< The state the button switches is on.
  bool filled = false; ///< A resting button has a background.
  bool quiet = false;  ///< Its glyph is muted until the mouse is over it.
};

/// A rounded button with one centered glyph, at the cursor.
bool IconButton(const ShellContext &context, const char *id, const char *icon, ImVec2 size,
                ButtonLook look = {});

[[nodiscard]] f32 TextWidth(std::string_view text);

/// `text` centered in the rectangle.
void CenteredText(ImDrawList &draw_list, ImVec2 min, ImVec2 max, ImU32 color,
                  std::string_view text);

} // namespace mosaic::editor
