#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/json.hpp>

#include "modules/editor_theme/theme_tokens.hpp"

namespace mosaic {
class Assets;
} // namespace mosaic

namespace mosaic::editor {

enum class SidebarMode : u8 {
  Expanded, ///< Icons, titles and the sidebar panels.
  Rail,     ///< Icons only.
  Compact,  ///< Hidden; slides over the content while the mouse is at the left edge.
};

/// Panels that share one dock area as tabs, first one in front. Exactly one of the sizes is set
/// when there are panels: a length in pixels at a UI scale of 1, or a share of the main area.
struct DockRegion {
  std::vector<std::string> panels{}; ///< Panel ids; unknown ones are skipped.
  f32 size_px = 0.0f;
  f32 fraction = 0.0f;
  bool operator==(const DockRegion &) const = default;
};

/// A layout preset. What `right` and `bottom` leave free belongs to `center`; `right` takes the
/// full height.
struct Workspace {
  std::string id{}; ///< File name without extension, such as "compose".
  std::string name{};
  std::string icon{}; ///< UTF-8 glyph of the icon font.
  SidebarMode sidebar = SidebarMode::Expanded;
  std::vector<std::string> sidebar_panels{}; ///< Top to bottom.
  std::vector<std::string> center{};
  DockRegion right{};
  DockRegion bottom{};
  std::vector<std::string> hidden{}; ///< Panels that start hidden. Optional in the file.
  ThemeGradient gradient{};
  bool own = false; ///< Made by the user, who can delete it.
  bool operator==(const Workspace &) const = default;
};

/// Reads a workspace document of schema_version 1. Fails with ParseFailure, naming the offending
/// key, under the same rules as ParseThemeTokens.
[[nodiscard]] Result<Workspace> ParseWorkspace(std::string_view id, JsonView document);
/// Every workspaces/*.json with the patches of mounted mods, by their "order" key, then id. Fails
/// when there is none or one of them does not parse.
[[nodiscard]] Result<std::vector<Workspace>> LoadWorkspaces(const Assets &assets);

} // namespace mosaic::editor
