#pragma once

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include <glm/vec2.hpp>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/json.hpp>
#include <mosaic/gfx_3d/material_asset.hpp>

namespace mosaic::editor {

/// What a texture slot reads, which colors its link.
enum class SlotType : u8 { Color, Normal, Data, Height };

struct MaterialSlot {
  std::string_view name{};
  std::string gfx_3d::MaterialAsset::*map = nullptr;
  SlotType type = SlotType::Color;
};

inline constexpr std::array<MaterialSlot, 5> kMaterialSlots{{
    {"Albedo", &gfx_3d::MaterialAsset::albedo_map, SlotType::Color},
    {"Normal", &gfx_3d::MaterialAsset::normal_map, SlotType::Normal},
    {"Occlusion, rough, metal", &gfx_3d::MaterialAsset::orm_map, SlotType::Data},
    {"Emissive", &gfx_3d::MaterialAsset::emissive_map, SlotType::Color},
    {"Height", &gfx_3d::MaterialAsset::height_map, SlotType::Height},
}};

struct TextureNode {
  std::string path{}; ///< Virtual path; no two nodes have the same.
  glm::vec2 position{0.0f};

  bool operator==(const TextureNode &) const = default;
};

/// A material with its graph. Every texture that a slot names has a node; a node that no slot names
/// is only kept with the places.
struct MaterialContent {
  gfx_3d::MaterialAsset asset{};
  glm::vec2 material{0.0f}; ///< Where the material node is.
  std::vector<TextureNode> textures{};

  bool operator==(const MaterialContent &) const = default;
};

/// The node of a file, made at `position` when there is none yet.
u32 AddTexture(MaterialContent &content, std::string_view path, glm::vec2 position);
/// Sets a slot to the file of a texture node. Fails for an index that does not exist.
[[nodiscard]] VoidResult LinkTexture(MaterialContent &content, u32 texture, u32 slot);
void UnlinkSlot(MaterialContent &content, u32 slot);
/// Removes a node and clears the slots that name its file.
void RemoveTexture(MaterialContent &content, u32 texture);
/// Makes a node, left of the material, for every file in use that has none.
void AddMissingNodes(MaterialContent &content);

/// The document that ReadMaterialPlaces takes.
[[nodiscard]] JsonValue WriteMaterialPlaces(const MaterialContent &content);
/// Puts the nodes of a places document into the content, then adds those that are missing. Entries
/// that cannot be read are left out. Fails on a document of another version.
[[nodiscard]] VoidResult ReadMaterialPlaces(JsonView document, MaterialContent &content);

/// The text of a material file. In `before`, the text that the file has, only the values are
/// replaced that differ between `opened` and `material`: `opened` may hold values of a mod's patch,
/// which do not belong into this file. All of them are written when `before` is not an object.
[[nodiscard]] Result<std::string> WriteMaterialText(const gfx_3d::MaterialAsset &material,
                                                    const gfx_3d::MaterialAsset &opened,
                                                    std::string_view before);

} // namespace mosaic::editor
