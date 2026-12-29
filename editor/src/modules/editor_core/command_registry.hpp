#pragma once

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/platform/keycodes.hpp>

namespace mosaic {
class App;
} // namespace mosaic

namespace mosaic::editor {

struct KeyChord {
  input::Keys key{};
  bool ctrl = false;
  bool shift = false;
  bool alt = false;
  constexpr bool operator==(const KeyChord &) const noexcept = default;
};

/// "Ctrl+Shift+S". ParseKeyChord reads the same form in any case and fails with ParseFailure.
[[nodiscard]] std::string FormatKeyChord(const KeyChord &chord);
[[nodiscard]] Result<KeyChord> ParseKeyChord(std::string_view text);
/// Whether a text field acts on this chord, such as a letter, Ctrl+Z or Ctrl+Left. It must not run
/// a command while one is being edited.
[[nodiscard]] bool IsTextEditingChord(const KeyChord &chord) noexcept;

/// An action the user can run from a menu, a shortcut or the command palette.
struct CommandDesc {
  std::string id{};       ///< Stable name such as "edit.undo", used by keymaps.
  std::string title{};    ///< "Undo"
  std::string category{}; ///< "Edit"
  std::string icon{};     ///< UTF-8 glyph of the icon font, may be empty.
  std::optional<KeyChord> shortcut{};
  /// Empty means always enabled.
  std::function<bool(App &)> enabled{};
  /// What to do so that it is enabled, such as "Select an entity first.", shown while it is not.
  std::string needs{};
  /// Whether the state the command switches is on; empty for a command that is no switch.
  std::function<bool(App &)> checked{};
  std::function<VoidResult(App &)> run{};
  /// Set by the registry: the shortcut without the user's keymap.
  std::optional<KeyChord> default_shortcut{};
};

/// Whose choice a keymap is. The user's goes over the one that comes with the editor.
enum class KeymapLayer : u8 { Shipped, User };

/// What a command does instead while a panel that edits something of its own has the focus, such as
/// undoing an edit of its graph rather than one of the scene.
struct FocusedCommand {
  std::string id{}; ///< Of a registered command.
  /// Empty means always enabled.
  std::function<bool(App &)> enabled{};
  std::function<VoidResult(App &)> run{};
};

/// The commands of the active modules. Main thread only.
class CommandRegistry {
public:
  /// Fails with InvalidArgument on an empty or used id, a missing run callback, or a shortcut that
  /// another command has.
  [[nodiscard]] VoidResult Add(CommandDesc desc);
  bool Remove(std::string_view id) noexcept;

  /// Pointers stay valid until a command is added or removed.
  [[nodiscard]] const CommandDesc *Find(std::string_view id) const noexcept;
  [[nodiscard]] const CommandDesc *FindByShortcut(const KeyChord &chord) const noexcept;
  /// In registration order.
  [[nodiscard]] std::span<const CommandDesc> All() const noexcept { return commands_; }

  /// Overrides shortcuts from a keymap document: an object of command id to chord text, or null for
  /// none. Ids that no command has are kept and used if one is added later. On an error nothing
  /// changes.
  [[nodiscard]] VoidResult ApplyKeymap(std::string_view json_text,
                                       KeymapLayer layer = KeymapLayer::User);
  /// Gives a command another shortcut, or none, as the user's choice. A command that had it loses
  /// it. Does nothing for an unknown id.
  void SetShortcut(std::string_view id, std::optional<KeyChord> shortcut);
  /// Takes back every choice of the user.
  void ResetShortcuts();
  /// The user's choices as a document for ApplyKeymap.
  [[nodiscard]] std::string UserKeymap() const;

  /// The panel with the focus sets what it replaces, and takes it back with an empty span when it
  /// loses the focus or is no longer drawn. The entries must outlive that.
  void SetFocused(std::span<const FocusedCommand> commands) noexcept {
    SetFocused(nullptr, commands);
  }
  /// Owner-keyed variant so one panel cannot clear another panel's focused commands.
  void SetFocused(const void *owner, std::span<const FocusedCommand> commands) noexcept {
    focused_owner_ = commands.empty() ? nullptr : owner;
    focused_ = commands;
  }
  void ClearFocused(const void *owner) noexcept {
    if (focused_owner_ == owner) {
      focused_owner_ = nullptr;
      focused_ = {};
    }
  }

  [[nodiscard]] bool IsEnabled(App &app, std::string_view id) const;
  /// What a disabled command needs, for the user. Empty while it is enabled.
  [[nodiscard]] std::string WhyDisabled(App &app, std::string_view id) const;
  /// Fails with InvalidArgument when the command is unknown or disabled, or with its own error.
  /// The command may add and remove commands.
  [[nodiscard]] VoidResult Run(App &app, std::string_view id) const;

private:
  struct Override {
    std::string id{};
    std::optional<KeyChord> shortcut{};
  };
  std::vector<CommandDesc> commands_{};
  [[nodiscard]] const FocusedCommand *FindFocused(std::string_view id) const noexcept;

  std::vector<Override> shipped_{};
  std::vector<Override> overrides_{}; // the user's
  const void *focused_owner_ = nullptr;
  std::span<const FocusedCommand> focused_{};
};

} // namespace mosaic::editor
