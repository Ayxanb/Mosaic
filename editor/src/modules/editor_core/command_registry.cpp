#include "modules/editor_core/command_registry.hpp"

#include <algorithm>
#include <array>
#include <utility>

#include <mosaic/base/json.hpp>

namespace mosaic::editor {

namespace {

using input::Keys;

struct KeyName {
  Keys key;
  std::string_view name;
};

constexpr auto kKeyNames = std::to_array<KeyName>({
    {Keys::A, "A"},
    {Keys::B, "B"},
    {Keys::C, "C"},
    {Keys::D, "D"},
    {Keys::E, "E"},
    {Keys::F, "F"},
    {Keys::G, "G"},
    {Keys::H, "H"},
    {Keys::I, "I"},
    {Keys::J, "J"},
    {Keys::K, "K"},
    {Keys::L, "L"},
    {Keys::M, "M"},
    {Keys::N, "N"},
    {Keys::O, "O"},
    {Keys::P, "P"},
    {Keys::Q, "Q"},
    {Keys::R, "R"},
    {Keys::S, "S"},
    {Keys::T, "T"},
    {Keys::U, "U"},
    {Keys::V, "V"},
    {Keys::W, "W"},
    {Keys::X, "X"},
    {Keys::Y, "Y"},
    {Keys::Z, "Z"},
    {Keys::Num0, "0"},
    {Keys::Num1, "1"},
    {Keys::Num2, "2"},
    {Keys::Num3, "3"},
    {Keys::Num4, "4"},
    {Keys::Num5, "5"},
    {Keys::Num6, "6"},
    {Keys::Num7, "7"},
    {Keys::Num8, "8"},
    {Keys::Num9, "9"},
    {Keys::F1, "F1"},
    {Keys::F2, "F2"},
    {Keys::F3, "F3"},
    {Keys::F4, "F4"},
    {Keys::F5, "F5"},
    {Keys::F6, "F6"},
    {Keys::F7, "F7"},
    {Keys::F8, "F8"},
    {Keys::F9, "F9"},
    {Keys::F10, "F10"},
    {Keys::F11, "F11"},
    {Keys::F12, "F12"},
    {Keys::F13, "F13"},
    {Keys::F14, "F14"},
    {Keys::F15, "F15"},
    {Keys::F16, "F16"},
    {Keys::F17, "F17"},
    {Keys::F18, "F18"},
    {Keys::F19, "F19"},
    {Keys::F20, "F20"},
    {Keys::F21, "F21"},
    {Keys::F22, "F22"},
    {Keys::F23, "F23"},
    {Keys::F24, "F24"},
    {Keys::Escape, "Escape"},
    {Keys::Tab, "Tab"},
    {Keys::CapsLock, "CapsLock"},
    {Keys::Enter, "Enter"},
    {Keys::Space, "Space"},
    {Keys::Backspace, "Backspace"},
    {Keys::Insert, "Insert"},
    {Keys::Delete, "Delete"},
    {Keys::Home, "Home"},
    {Keys::End, "End"},
    {Keys::PageUp, "PageUp"},
    {Keys::PageDown, "PageDown"},
    {Keys::Left, "Left"},
    {Keys::Up, "Up"},
    {Keys::Right, "Right"},
    {Keys::Down, "Down"},
    {Keys::NumLock, "NumLock"},
    {Keys::ScrollLock, "ScrollLock"},
    {Keys::Numpad0, "Numpad0"},
    {Keys::Numpad1, "Numpad1"},
    {Keys::Numpad2, "Numpad2"},
    {Keys::Numpad3, "Numpad3"},
    {Keys::Numpad4, "Numpad4"},
    {Keys::Numpad5, "Numpad5"},
    {Keys::Numpad6, "Numpad6"},
    {Keys::Numpad7, "Numpad7"},
    {Keys::Numpad8, "Numpad8"},
    {Keys::Numpad9, "Numpad9"},
    {Keys::NumpadMultiply, "NumpadMultiply"},
    {Keys::NumpadAdd, "NumpadAdd"},
    {Keys::NumpadSeparator, "NumpadSeparator"},
    {Keys::NumpadSubtract, "NumpadSubtract"},
    {Keys::NumpadDecimal, "NumpadDecimal"},
    {Keys::NumpadDivide, "NumpadDivide"},
    {Keys::PrintScreen, "PrintScreen"},
    {Keys::Pause, "Pause"},
    {Keys::Apps, "Apps"},
    {Keys::Sleep, "Sleep"},
    {Keys::Semicolon, ";"},
    {Keys::Equals, "="},
    {Keys::Comma, ","},
    {Keys::Minus, "-"},
    {Keys::Period, "."},
    {Keys::Slash, "/"},
    {Keys::Grave, "`"},
    {Keys::LBracket, "["},
    {Keys::Backslash, "\\"},
    {Keys::RBracket, "]"},
    {Keys::Apostrophe, "'"},
});

[[nodiscard]] bool EqualsIgnoreCase(std::string_view a, std::string_view b) noexcept {
  const auto lower = [](char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
  };
  return std::ranges::equal(a, b, {}, lower, lower);
}

[[nodiscard]] Error Invalid(std::string message) {
  return Error{ErrorCategory::InvalidArgument, std::move(message)};
}

} // namespace

bool IsTextEditingChord(const KeyChord &chord) noexcept {
  using input::Keys;
  if (chord.alt || (chord.key >= Keys::F1 && chord.key <= Keys::F24)) {
    return false;
  }
  constexpr Keys kWithCtrl[] = {Keys::A,     Keys::C,         Keys::V,      Keys::X,
                                Keys::Y,     Keys::Z,         Keys::Left,   Keys::Right,
                                Keys::Up,    Keys::Down,      Keys::Home,   Keys::End,
                                Keys::Enter, Keys::Backspace, Keys::Insert, Keys::Delete};
  return !chord.ctrl || std::ranges::contains(kWithCtrl, chord.key);
}

std::string FormatKeyChord(const KeyChord &chord) {
  const auto it = std::ranges::find(kKeyNames, chord.key, &KeyName::key);
  if (it == kKeyNames.end()) {
    return {};
  }
  std::string text;
  if (chord.ctrl) {
    text += "Ctrl+";
  }
  if (chord.shift) {
    text += "Shift+";
  }
  if (chord.alt) {
    text += "Alt+";
  }
  text += it->name;
  return text;
}

Result<KeyChord> ParseKeyChord(std::string_view text) {
  const auto failure = [text] {
    return std::unexpected(
        Error{ErrorCategory::ParseFailure, "'" + std::string(text) + "' is not a key chord"});
  };
  KeyChord chord;
  std::string_view rest = text;
  for (size_t plus = rest.find('+'); plus != std::string_view::npos; plus = rest.find('+')) {
    const std::string_view part = rest.substr(0u, plus);
    bool *modifier = EqualsIgnoreCase(part, "Ctrl")    ? &chord.ctrl
                     : EqualsIgnoreCase(part, "Shift") ? &chord.shift
                     : EqualsIgnoreCase(part, "Alt")   ? &chord.alt
                                                       : nullptr;
    if (!modifier || *modifier) {
      return failure();
    }
    *modifier = true;
    rest.remove_prefix(plus + 1u);
  }
  const auto it = std::ranges::find_if(
      kKeyNames, [rest](const KeyName &entry) { return EqualsIgnoreCase(entry.name, rest); });
  if (it == kKeyNames.end()) {
    return failure();
  }
  chord.key = it->key;
  return chord;
}

VoidResult CommandRegistry::Add(CommandDesc desc) {
  if (desc.id.empty() || Find(desc.id)) {
    return std::unexpected(Invalid("command id '" + desc.id + "' is empty or already used"));
  }
  if (!desc.run) {
    return std::unexpected(Invalid("command '" + desc.id + "' has no run callback"));
  }

  // The last choice for the id, or null.
  const auto choice = [this](std::string_view id) -> const Override * {
    for (const std::vector<Override> *layer : {&overrides_, &shipped_}) {
      if (const auto it = std::ranges::find(*layer, id, &Override::id); it != layer->end()) {
        return &*it;
      }
    }
    return nullptr;
  };
  const auto shipped = std::ranges::find(shipped_, desc.id, &Override::id);
  desc.default_shortcut = shipped != shipped_.end() ? shipped->shortcut : desc.shortcut;
  const Override *const own = choice(desc.id);
  if (own != nullptr) {
    desc.shortcut = own->shortcut;
  }
  if (desc.shortcut) {
    const auto holder = std::ranges::find(commands_, desc.shortcut, &CommandDesc::shortcut);
    if (holder != commands_.end()) {
      // A keymap choice beats a default; two defaults are a mistake of the program.
      if (own != nullptr) {
        holder->shortcut.reset();
      } else if (choice(holder->id) != nullptr) {
        desc.shortcut.reset();
      } else {
        return std::unexpected(Invalid("shortcut " + FormatKeyChord(*desc.shortcut) + " of '" +
                                       desc.id + "' belongs to '" + holder->id + "'"));
      }
    }
  }
  // Taking back the user's choices must not give one shortcut to two commands.
  if (desc.default_shortcut) {
    const auto twin =
        std::ranges::find(commands_, desc.default_shortcut, &CommandDesc::default_shortcut);
    if (twin != commands_.end()) {
      (shipped != shipped_.end() ? twin->default_shortcut : desc.default_shortcut).reset();
    }
  }
  commands_.push_back(std::move(desc));
  return {};
}

bool CommandRegistry::Remove(std::string_view id) noexcept {
  return std::erase_if(commands_, [id](const CommandDesc &c) { return c.id == id; }) > 0u;
}

const CommandDesc *CommandRegistry::Find(std::string_view id) const noexcept {
  const auto it = std::ranges::find(commands_, id, &CommandDesc::id);
  return it == commands_.end() ? nullptr : &*it;
}

const CommandDesc *CommandRegistry::FindByShortcut(const KeyChord &chord) const noexcept {
  const auto it = std::ranges::find(commands_, std::optional(chord), &CommandDesc::shortcut);
  return it == commands_.end() ? nullptr : &*it;
}

VoidResult CommandRegistry::ApplyKeymap(std::string_view json_text, KeymapLayer layer) {
  MOSAIC_TRY_ASSIGN(const JsonValue document, JsonValue::Parse(json_text));
  if (!document.IsObject()) {
    return std::unexpected(Error{ErrorCategory::ParseFailure, "a keymap must be a JSON object"});
  }

  std::vector<Override> &kept = layer == KeymapLayer::User ? overrides_ : shipped_;
  std::vector<Override> merged = kept;
  std::vector<Override> changes;
  std::optional<Error> error;
  document.View().ForEachMember([&](std::string_view id, JsonView value) {
    Override change{std::string(id), std::nullopt};
    if (!value.IsNull()) {
      const auto text = value.AsString();
      const auto chord = text ? ParseKeyChord(*text) : Result<KeyChord>(std::unexpected(Error{}));
      if (!chord) {
        error = Error{ErrorCategory::ParseFailure,
                      "keymap entry '" + change.id + "' is neither a key chord nor null"};
        return;
      }
      change.shortcut = *chord;
    }
    changes.push_back(std::move(change));
  });
  if (error) {
    return std::unexpected(std::move(*error));
  }
  for (const Override &change : changes) {
    std::erase_if(merged, [&](const Override &o) { return o.id == change.id; });
    merged.push_back(change);
  }

  std::vector<std::optional<KeyChord>> shortcuts;
  for (const CommandDesc &command : commands_) {
    const auto it = std::ranges::find(changes, command.id, &Override::id);
    shortcuts.push_back(it != changes.end() ? it->shortcut : command.shortcut);
  }
  for (size_t i = 0u; i < shortcuts.size(); ++i) {
    for (size_t j = i + 1u; j < shortcuts.size(); ++j) {
      if (shortcuts[i] && shortcuts[i] == shortcuts[j]) {
        return std::unexpected(Invalid("keymap gives " + FormatKeyChord(*shortcuts[i]) + " to '" +
                                       commands_[i].id + "' and '" + commands_[j].id + "'"));
      }
    }
  }
  for (size_t i = 0u; i < merged.size(); ++i) {
    for (size_t j = i + 1u; j < merged.size(); ++j) {
      if (merged[i].shortcut && merged[i].shortcut == merged[j].shortcut) {
        return std::unexpected(Invalid("keymap gives " + FormatKeyChord(*merged[i].shortcut) +
                                       " to '" + merged[i].id + "' and '" + merged[j].id + "'"));
      }
    }
  }

  for (size_t i = 0u; i < commands_.size(); ++i) {
    commands_[i].shortcut = shortcuts[i];
    if (layer == KeymapLayer::Shipped) {
      commands_[i].default_shortcut = shortcuts[i];
    }
  }
  kept = std::move(merged);
  return {};
}

void CommandRegistry::SetShortcut(std::string_view id, std::optional<KeyChord> shortcut) {
  const auto command = std::ranges::find(commands_, id, &CommandDesc::id);
  if (command == commands_.end()) {
    return;
  }
  const auto choose = [this](CommandDesc &of, std::optional<KeyChord> chord) {
    std::erase_if(overrides_, [&](const Override &o) { return o.id == of.id; });
    if (chord != of.default_shortcut) {
      overrides_.push_back({of.id, chord});
    }
    of.shortcut = chord;
  };
  if (shortcut) {
    for (CommandDesc &other : commands_) {
      if (other.id != command->id && other.shortcut == shortcut) {
        choose(other, std::nullopt);
      }
    }
  }
  choose(*command, shortcut);
}

void CommandRegistry::ResetShortcuts() {
  overrides_.clear();
  for (CommandDesc &command : commands_) {
    command.shortcut = command.default_shortcut;
  }
}

std::string CommandRegistry::UserKeymap() const {
  JsonValue document = JsonValue::Object();
  for (const Override &choice : overrides_) {
    const std::string text = choice.shortcut ? FormatKeyChord(*choice.shortcut) : std::string();
    (void)document.Set(choice.id,
                       choice.shortcut ? JsonValue(std::string_view(text)) : JsonValue());
  }
  return document.Dump(2) + "\n";
}

bool CommandRegistry::IsEnabled(App &app, std::string_view id) const {
  const CommandDesc *command = Find(id);
  if (!command) {
    return false;
  }
  // A copy, because the callback may remove its own command.
  const FocusedCommand *const focused = FindFocused(id);
  const auto enabled = focused ? focused->enabled : command->enabled;
  return !enabled || enabled(app);
}

std::string CommandRegistry::WhyDisabled(App &app, std::string_view id) const {
  const CommandDesc *const command = Find(id);
  if (command == nullptr || IsEnabled(app, id)) {
    return {};
  }
  // In a panel that edits something of its own, the command is about that.
  if (FindFocused(id) != nullptr) {
    return "There is nothing for it to do in this panel.";
  }
  return command->needs.empty() ? "Not available right now." : command->needs;
}

const FocusedCommand *CommandRegistry::FindFocused(std::string_view id) const noexcept {
  const auto found = std::ranges::find(focused_, id, &FocusedCommand::id);
  return found == focused_.end() ? nullptr : &*found;
}

VoidResult CommandRegistry::Run(App &app, std::string_view id) const {
  const CommandDesc *command = Find(id);
  if (!command) {
    return std::unexpected(Invalid("unknown command '" + std::string(id) + "'"));
  }
  const FocusedCommand *const focused = FindFocused(id);
  const auto run = focused ? focused->run : command->run;
  if (!run) {
    return std::unexpected(
        Invalid("focused command '" + std::string(id) + "' has no run callback"));
  }
  if (!IsEnabled(app, id)) {
    return std::unexpected(
        Invalid("command '" + std::string(id) + "' is disabled: " + WhyDisabled(app, id)));
  }
  return run(app);
}

} // namespace mosaic::editor
