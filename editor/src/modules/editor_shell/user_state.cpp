#include "modules/editor_shell/user_state.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <optional>
#include <span>
#include <utility>

#include <mosaic/base/json.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/platform/filesystem.hpp>

namespace mosaic::editor {

namespace {

constexpr std::array<std::string_view, 3> kModes = {"expanded", "rail", "compact"};

[[nodiscard]] std::unexpected<Error> Invalid() {
  return std::unexpected(Error{ErrorCategory::ParseFailure, "not a state of this version"});
}

[[nodiscard]] std::optional<std::string> Text(JsonView object, std::string_view key) {
  const std::optional<JsonView> value = object.Find(key);
  if (!value)
    return std::nullopt;
  const auto text = value->AsString();
  return text ? std::optional<std::string>(*text) : std::nullopt;
}

[[nodiscard]] std::optional<f32> OptionalNonNegativeFloat(JsonView object, std::string_view key,
                                                          bool &valid) {
  const std::optional<JsonView> value = object.Find(key);
  if (!value)
    return 0.0f;
  const auto number = value->AsF64();
  if (!number || *number < 0.0) {
    valid = false;
    return std::nullopt;
  }
  return static_cast<f32>(*number);
}

} // namespace

Result<UserState> LoadUserState(std::string_view file) {
  if (!platform::fs::Exists(file))
    return UserState{};
  std::string text;
  MOSAIC_TRY(platform::fs::ReadTextFile(file, &text));
  MOSAIC_TRY_ASSIGN(const JsonValue document, JsonValue::Parse(text));

  const std::optional<JsonView> version = document.Find("schema_version");
  const std::optional<std::string> active = Text(document.View(), "workspace");
  const std::optional<JsonView> workspaces = document.Find("workspaces");
  if (!version || version->AsI64().value_or(0) != 1 || !active || !workspaces ||
      !workspaces->IsObject())
    return Invalid();

  UserState state;
  state.active = *active;
  if (const auto reduced = document.Find("reduce_motion"))
    state.reduce_motion = reduced->AsBool().value_or(false);
  workspaces->ForEachMember([&](std::string_view id, JsonView entry) {
    bool valid = true;
    const std::optional<std::string> sidebar = Text(entry, "sidebar");
    std::optional<std::string> layout = Text(entry, "layout");
    std::optional<std::string> key = Text(entry, "layout_key");
    const auto compact_left = OptionalNonNegativeFloat(entry, "compact_left_px", valid);
    const auto compact_right = OptionalNonNegativeFloat(entry, "compact_right_px", valid);
    const auto compact_bottom = OptionalNonNegativeFloat(entry, "compact_bottom_px", valid);
    const auto mode = std::ranges::find(kModes, sidebar.value_or(std::string()));
    if (!valid || !layout || !key || mode == kModes.end())
      return;
    state.workspaces.emplace(std::string(id),
                             WorkspaceState{static_cast<SidebarMode>(mode - kModes.begin()),
                                            *std::move(layout), *std::move(key), *compact_left,
                                            *compact_right, *compact_bottom});
  });
  return state;
}

VoidResult SaveUserState(std::string_view file, const UserState &state) {
  // Set cannot fail on an object.
  JsonValue workspaces = JsonValue::Object();
  for (const auto &[id, entry] : state.workspaces) {
    JsonValue object = JsonValue::Object();
    (void)object.Set("sidebar", JsonValue(kModes[static_cast<size_t>(entry.sidebar)]));
    (void)object.Set("layout", JsonValue(std::string_view(entry.layout)));
    (void)object.Set("layout_key", JsonValue(std::string_view(entry.layout_key)));
    if (entry.compact_left_px > 0.0f)
      (void)object.Set("compact_left_px", JsonValue(static_cast<f64>(entry.compact_left_px)));
    if (entry.compact_right_px > 0.0f)
      (void)object.Set("compact_right_px", JsonValue(static_cast<f64>(entry.compact_right_px)));
    if (entry.compact_bottom_px > 0.0f)
      (void)object.Set("compact_bottom_px", JsonValue(static_cast<f64>(entry.compact_bottom_px)));
    (void)workspaces.Set(id, std::move(object));
  }
  JsonValue document = JsonValue::Object();
  (void)document.Set("schema_version", JsonValue(1));
  (void)document.Set("workspace", JsonValue(std::string_view(state.active)));
  (void)document.Set("reduce_motion", JsonValue(state.reduce_motion));
  (void)document.Set("workspaces", std::move(workspaces));

  const auto directory = PathFromUtf8<std::filesystem::path>(file).parent_path();
  if (!directory.empty())
    MOSAIC_TRY(platform::fs::CreateDirectories(directory));
  const std::string text = document.Dump(2) + "\n";
  return platform::fs::WriteFileAtomic(file, std::as_bytes(std::span(text)));
}

} // namespace mosaic::editor
