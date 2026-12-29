#pragma once

#include <array>
#include <string>

#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_shell/shell_widgets.hpp"

namespace mosaic::editor {

/// The list of all commands with their shortcuts, to change them by pressing the new keys.
class ShortcutEditor {
public:
  void Open() noexcept { open_ = true; }
  [[nodiscard]] bool IsOpen() const noexcept { return open_; }
  /// What was pressed while it is open. It becomes the shortcut of the command that waits for one.
  void Press(CommandRegistry &commands, const KeyChord &chord);
  /// Call every frame, outside any window. Returns whether a shortcut has changed since the last
  /// call.
  [[nodiscard]] bool Draw(const ShellContext &context);

private:
  void DrawRow(const ShellContext &context, const CommandDesc &command);

  std::string waiting_{}; // command that gets the next keys
  std::string message_{};
  std::array<char, 64> search_{};
  bool open_ = false;
  bool changed_ = false;
  bool pressed_ = false; // this frame's keys went to a command and do not close the card
};

} // namespace mosaic::editor
