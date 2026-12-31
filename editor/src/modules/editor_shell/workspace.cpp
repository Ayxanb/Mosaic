#include "modules/editor_shell/workspace.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <initializer_list>
#include <optional>
#include <span>
#include <tuple>
#include <utility>

#include <mosaic/assets/assets.hpp>

namespace mosaic::editor {

namespace {

constexpr std::string_view kDirectory = "workspaces/";
constexpr std::string_view kExtension = ".json";
constexpr f64 kLargestRegionPx = 10000.0;
constexpr i64 kLargestOrder = 1'000'000;

/// Reads a document and keeps the first problem, so that a whole one can be read before looking.
struct Reader {
  std::optional<Error> error{};
  std::vector<std::string> panels{}; // every panel id read so far

  void Fail(std::string_view key, std::string_view problem) {
    if (!error)
      error.emplace(ErrorCategory::ParseFailure, std::format("{}: {}", key, problem));
  }

  /// The object must hold exactly the required keys and any of the optional ones.
  void Keys(JsonView object, std::string_view path,
            std::initializer_list<std::string_view> required,
            std::initializer_list<std::string_view> optional = {}) {
    if (!object.IsObject()) {
      Fail(path.empty() ? "workspace" : path, "expected an object");
      return;
    }
    const auto full = [path](std::string_view key) {
      return path.empty() ? std::string(key) : std::format("{}.{}", path, key);
    };
    object.ForEachMember([&](std::string_view key, JsonView) {
      if (std::ranges::find(required, key) == required.end() &&
          std::ranges::find(optional, key) == optional.end())
        Fail(full(key), "unknown key");
    });
    for (const std::string_view key : required) {
      if (!object.Contains(key))
        Fail(full(key), "missing key");
    }
  }

  [[nodiscard]] std::string Text(JsonView value, std::string_view key) {
    const auto text = value.AsString();
    if (!text || text->empty()) {
      Fail(key, "expected a non-empty string");
      return {};
    }
    return std::string(*text);
  }

  [[nodiscard]] f32 Size(JsonView value, std::string_view key, f64 below) {
    const auto number = value.AsF64();
    if (!number || !(*number > 0.0 && *number < below)) {
      Fail(key, std::format("expected a number above 0 and below {}", below));
      return 0.0f;
    }
    return static_cast<f32>(*number);
  }

  [[nodiscard]] std::vector<std::string> PanelList(JsonView value, std::string_view key) {
    std::vector<std::string> list;
    if (!value.IsArray()) {
      Fail(key, "expected an array of panel ids");
      return list;
    }
    for (u64 i = 0u; i < value.Size(); ++i) {
      std::string id = Text(value.At(i), key);
      // A window cannot be in two places at once.
      if (std::ranges::find(panels, id) != panels.end())
        Fail(key, std::format("panel '{}' is placed twice", id));
      panels.push_back(id);
      list.push_back(std::move(id));
    }
    return list;
  }

  /// Panels that `list` names out of those that were placed before.
  [[nodiscard]] std::vector<std::string> Placed(JsonView value) {
    constexpr std::string_view key = "hidden";
    std::vector<std::string> list;
    if (!value.IsArray()) {
      Fail(key, "expected an array of panel ids");
      return list;
    }
    for (u64 i = 0u; i < value.Size(); ++i) {
      list.push_back(Text(value.At(i), key));
      if (std::ranges::find(panels, list.back()) == panels.end())
        Fail(key, std::format("panel '{}' has no place in the workspace", list.back()));
    }
    return list;
  }

  [[nodiscard]] DockRegion Region(JsonView value, std::string_view key) {
    Keys(value, key, {"panels"}, {"size_px", "fraction"});
    DockRegion region;
    region.panels =
        PanelList(value.Find("panels").value_or(JsonView{}), std::format("{}.panels", key));
    const std::optional<JsonView> size = value.Find("size_px");
    const std::optional<JsonView> fraction = value.Find("fraction");
    const int given = static_cast<int>(size.has_value()) + static_cast<int>(fraction.has_value());
    if (given != (region.panels.empty() ? 0 : 1)) {
      Fail(key, region.panels.empty() ? "a region without panels has no size"
                                      : "expected exactly one of size_px and fraction");
      return region;
    }
    if (size)
      region.size_px = Size(*size, std::format("{}.size_px", key), kLargestRegionPx);
    if (fraction)
      region.fraction = Size(*fraction, std::format("{}.fraction", key), 1.0);
    return region;
  }

  [[nodiscard]] SidebarMode Sidebar(JsonView value) {
    constexpr std::array<std::string_view, 3> kModes = {"expanded", "rail", "compact"};
    const std::string text = Text(value, "sidebar");
    const auto found = std::ranges::find(kModes, text);
    if (found == kModes.end()) {
      Fail("sidebar", "expected \"expanded\", \"rail\" or \"compact\"");
      return SidebarMode::Expanded;
    }
    return static_cast<SidebarMode>(found - kModes.begin());
  }

  [[nodiscard]] ThemeGradient Gradient(JsonView value) {
    ThemeGradient gradient;
    if (!value.IsArray() || value.Size() < 2u || value.Size() > 3u) {
      Fail("gradient", "expected two or three colors");
      return gradient;
    }
    gradient.count = static_cast<u32>(value.Size());
    for (u32 i = 0u; i < gradient.count; ++i) {
      const std::string text = Text(value.At(i), "gradient");
      bool valid = text.size() == 7u && text.front() == '#';
      glm::vec4 color{0.0f, 0.0f, 0.0f, 1.0f};
      for (u32 channel = 0u; valid && channel < 3u; ++channel) {
        const char *first = text.data() + 1u + 2u * channel;
        u32 byte = 0u;
        const auto [end, code] = std::from_chars(first, first + 2, byte, 16);
        valid = code == std::errc{} && end == first + 2;
        color[static_cast<int>(channel)] = static_cast<f32>(byte) / 255.0f;
      }
      if (!valid)
        Fail("gradient", "expected colors as \"#RRGGBB\"");
      gradient.stops[i] = color;
    }
    return gradient;
  }
};

} // namespace

Result<Workspace> ParseWorkspace(std::string_view id, JsonView document) {
  Reader reader;
  const auto get = [&](std::string_view key) { return document.Find(key).value_or(JsonView{}); };

  // Checked first, so that a file of a later schema is not reported as having unknown keys.
  if (document.IsObject() && get("schema_version").AsI64().value_or(0) != 1)
    reader.Fail("schema_version", "expected 1");
  reader.Keys(document, {},
              {"schema_version", "order", "name", "icon", "sidebar", "sidebar_panels", "center",
               "right", "bottom", "gradient"},
              {"hidden"});
  const auto order = get("order").AsI64();
  if (!order || *order < -kLargestOrder || *order > kLargestOrder)
    reader.Fail("order", "expected a whole number");

  Workspace workspace;
  workspace.id = id;
  workspace.name = reader.Text(get("name"), "name");
  workspace.icon = reader.Text(get("icon"), "icon");
  workspace.sidebar = reader.Sidebar(get("sidebar"));
  workspace.sidebar_panels = reader.PanelList(get("sidebar_panels"), "sidebar_panels");
  workspace.center = reader.PanelList(get("center"), "center");
  workspace.right = reader.Region(get("right"), "right");
  workspace.bottom = reader.Region(get("bottom"), "bottom");
  workspace.gradient = reader.Gradient(get("gradient"));
  if (document.Contains("hidden"))
    workspace.hidden = reader.Placed(get("hidden"));

  if (reader.error)
    return std::unexpected(*std::move(reader.error));
  return workspace;
}

Result<std::vector<Workspace>> LoadWorkspaces(const Assets &assets) {
  MOSAIC_TRY_ASSIGN(const std::vector<std::string> paths, assets.Enumerate("workspaces"));
  std::vector<std::pair<i64, Workspace>> ordered;
  for (const std::string &path : paths) {
    std::string_view id = path;
    if (!id.starts_with(kDirectory) || !id.ends_with(kExtension))
      continue;
    id.remove_prefix(kDirectory.size());
    id.remove_suffix(kExtension.size());
    if (id.find('/') != std::string_view::npos)
      continue;
    MOSAIC_TRY_ASSIGN(const PatchedJsonResult document, assets.ResolvePatchedJson(path));
    Result<Workspace> workspace = ParseWorkspace(id, document.value.View());
    if (!workspace)
      return std::unexpected(std::move(workspace).error().WithContext(path));
    // ParseWorkspace has checked that the key is there and whole.
    const i64 order = document.value.Find("order")->AsI64().value_or(0);
    ordered.emplace_back(order, *std::move(workspace));
  }
  if (ordered.empty()) {
    return std::unexpected(
        Error{ErrorCategory::FileNotFound, "the content has no workspaces/*.json"});
  }
  std::ranges::sort(ordered, [](const auto &a, const auto &b) {
    return std::tie(a.first, a.second.id) < std::tie(b.first, b.second.id);
  });
  std::vector<Workspace> workspaces;
  workspaces.reserve(ordered.size());
  for (auto &[order, workspace] : ordered)
    workspaces.push_back(std::move(workspace));
  return workspaces;
}

} // namespace mosaic::editor
