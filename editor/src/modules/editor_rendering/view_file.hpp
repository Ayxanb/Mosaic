#pragma once

#include <string>
#include <string_view>

#include <mosaic/base/error.hpp>

#include "scene_view/view_settings.hpp"

namespace mosaic::editor {

/// Where a project keeps its view settings, relative to its root.
inline constexpr std::string_view kViewFile = ".editor/view.json";

[[nodiscard]] std::string WriteViewSettings(const ViewSettings &settings);

/// Members that are missing keep their defaults, and numbers are brought into the ranges that the
/// panels offer. Fails when the text is no JSON object.
[[nodiscard]] Result<ViewSettings> ReadViewSettings(std::string_view text);

} // namespace mosaic::editor
