#pragma once

#include <span>
#include <string>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/json.hpp>

#include "modules/editor_assets/asset_index.hpp"

namespace mosaic::editor {

enum class JsonChange : u8 { Same, Added, Removed, Changed };

/// One line of two documents shown side by side.
struct JsonRow {
  std::string left{};  ///< Empty where the first document has no line here.
  std::string right{}; ///< Empty where the last document has no line here.
  u32 depth = 0u;
  JsonChange change = JsonChange::Same;
  /// The first layer from which the line stays as the last document has it; for a removed line, the
  /// layer that removed it.
  u32 origin = 0u;
};

/// The aligned lines of the first and the last of `layers`, one document per step of a merge.
/// Arrays align at their common ends; short arrays of plain values take one line.
[[nodiscard]] std::vector<JsonRow> CompareJson(std::span<const JsonValue> layers);

/// The document of `file` after each pack that has it: the first alone, then with each further one
/// merged in, as the engine composes them.
[[nodiscard]] Result<std::vector<JsonValue>> PatchLayers(const AssetIndex &index,
                                                         const AssetFile &file);

} // namespace mosaic::editor
