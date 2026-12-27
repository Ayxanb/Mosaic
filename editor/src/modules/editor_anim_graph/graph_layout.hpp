#pragma once

#include <glm/vec2.hpp>

#include <mosaic/animation/anim_graph.hpp>
#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/json.hpp>

#include "modules/editor_anim_graph/graph_model.hpp"
#include "node_graph/graph_canvas.hpp"

namespace mosaic::editor {

[[nodiscard]] glm::vec2 NodeExtent(const animation::GraphNode &node) noexcept;

/// A readable arrangement of the graph and everything nested in it: what a node needs is left of
/// it, states follow each other from the default one, and nothing overlaps.
[[nodiscard]] GraphPlaces ArrangeGraph(const animation::AnimGraphAsset &asset);

/// The document that ReadPlaces takes.
[[nodiscard]] JsonValue WritePlaces(const GraphPlaces &places);
/// Reads the places of a graph. Whatever does not fit the asset, which may have been changed
/// elsewhere, is arranged anew. Fails on a document of another version.
[[nodiscard]] Result<GraphPlaces> ReadPlaces(JsonView document,
                                             const animation::AnimGraphAsset &asset);

} // namespace mosaic::editor
