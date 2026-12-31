#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>

#include <mosaic/animation/anim_graph.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/base/json.hpp>
#include <mosaic/gfx_3d/material_asset.hpp>

#include "fuzz_mem_zip.hpp"
#include "fuzz_mutator.hpp"
#include "modules/editor_anim_graph/graph_layout.hpp"
#include "modules/editor_assets/json_compare.hpp"
#include "modules/editor_material/material_model.hpp"
#include "modules/editor_shell/workspace.hpp"
#include "modules/editor_theme/theme_tokens.hpp"

namespace {

using namespace mosaic::editor;

/* The JSON documents of a project or a theme pack that the editor's panels read. */
void FuzzDocument(std::span<const std::uint8_t> bytes) {
  const std::string_view text(reinterpret_cast<const char *>(bytes.data()), bytes.size());
  auto parsed = mosaic::JsonValue::Parse(text);
  if (!parsed)
    return;
  const mosaic::JsonView document = parsed->View();

  if (const auto theme = ParseThemeTokens(document))
    (void)WriteThemeTokens(*theme);
  (void)ParseWorkspace("fuzz", document);

  /* Places belong to an asset: the one in the same file, else a graph with a nested one. */
  const std::array<mosaic::fuzz::MemZipEntry, 1> entries{{{"g.animgraph", bytes}}};
  mosaic::Assets assets;
  if (!assets.MountZipMemory("fuzz", mosaic::fuzz::MakeStoredZip(entries), 0))
    return;
  mosaic::animation::AnimGraphAsset graph;
  if (auto own = mosaic::animation::LoadGraph(assets, "g.animgraph")) {
    graph = std::move(*own);
  } else {
    graph.nodes.resize(3u);
    graph.sub_graphs.resize(1u);
    graph.sub_graphs[0].nodes.resize(2u);
  }
  (void)WritePlaces(ArrangeGraph(graph));
  if (const auto places = ReadPlaces(document, graph))
    (void)WritePlaces(*places);

  MaterialContent content;
  if (auto material = mosaic::gfx_3d::ReadMaterialAsset(document, "fuzz")) {
    content.asset = *material;
    (void)WriteMaterialText(content.asset, mosaic::gfx_3d::MaterialAsset{}, text);
  }
  if (ReadMaterialPlaces(document, content))
    (void)WriteMaterialPlaces(content);

  auto first = mosaic::JsonValue::Parse(R"({"a":[1,2,{"b":3}],"nodes":[],"name":"x"})");
  if (first) {
    const std::array<mosaic::JsonValue, 2> layers{std::move(*first), std::move(*parsed)};
    (void)CompareJson(layers);
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  FuzzDocument(std::span<const std::uint8_t>(data, size));
#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
  mosaic::fuzz::RunTextCorpusOnce(
      0x444F43554D454E54ull,
      {R"({"schema_version":1,"nodes":[{"at":[0,0]},{"at":[10,5]},{"at":[20.5,-3]}],"sub_graphs":[{"nodes":[{"at":[1,2]},{"at":[3,4]}]}]})",
       R"({"schema_version":1,"material":[1,2],"base_color":[1,1,1,1],"textures":[{"path":"a.png","position":[3,4]}]})"},
      640u, FuzzDocument);
#endif
  return 0;
}
