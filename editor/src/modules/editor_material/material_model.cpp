#include "modules/editor_material/material_model.hpp"

#include <algorithm>
#include <utility>

namespace mosaic::editor {

namespace {

constexpr u64 kVersion = 1u;
constexpr glm::vec2 kColumn{-280.0f, 0.0f};
constexpr f32 kStep = 140.0f;          // a texture node with its picture, and a gap
constexpr size_t kMaxTextures = 1024u; // that a file places; the rest are left out

[[nodiscard]] JsonValue Point(glm::vec2 position) {
  JsonValue point = JsonValue::Array();
  (void)point.Push(JsonValue(position.x));
  (void)point.Push(JsonValue(position.y));
  return point;
}

[[nodiscard]] glm::vec2 PointOf(JsonView point, glm::vec2 fallback) {
  if (!point.IsArray() || point.Size() != 2u) {
    return fallback;
  }
  return {static_cast<f32>(point.At(0u).AsF64().value_or(fallback.x)),
          static_cast<f32>(point.At(1u).AsF64().value_or(fallback.y))};
}

} // namespace

u32 AddTexture(MaterialContent &content, std::string_view path, glm::vec2 position) {
  const auto found = std::ranges::find(content.textures, path, &TextureNode::path);
  if (found != content.textures.end()) {
    return static_cast<u32>(found - content.textures.begin());
  }
  content.textures.push_back({std::string(path), position});
  return static_cast<u32>(content.textures.size() - 1u);
}

VoidResult LinkTexture(MaterialContent &content, u32 texture, u32 slot) {
  if (texture >= content.textures.size() || slot >= kMaterialSlots.size()) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "there is no such texture or slot"});
  }
  content.asset.*kMaterialSlots[slot].map = content.textures[texture].path;
  return {};
}

void UnlinkSlot(MaterialContent &content, u32 slot) {
  if (slot < kMaterialSlots.size()) {
    (content.asset.*kMaterialSlots[slot].map).clear();
  }
}

void RemoveTexture(MaterialContent &content, u32 texture) {
  if (texture >= content.textures.size()) {
    return;
  }
  for (const MaterialSlot &slot : kMaterialSlots) {
    if (content.asset.*slot.map == content.textures[texture].path) {
      (content.asset.*slot.map).clear();
    }
  }
  content.textures.erase(content.textures.begin() + static_cast<std::ptrdiff_t>(texture));
}

void AddMissingNodes(MaterialContent &content) {
  for (const MaterialSlot &slot : kMaterialSlots) {
    const std::string &path = content.asset.*slot.map;
    if (path.empty()) {
      continue;
    }
    glm::vec2 position = content.material + kColumn;
    // Below whatever is in that column.
    for (const TextureNode &node : content.textures) {
      if (node.position.x == position.x) {
        position.y = std::max(position.y, node.position.y + kStep);
      }
    }
    AddTexture(content, path, position);
  }
}

JsonValue WriteMaterialPlaces(const MaterialContent &content) {
  JsonValue textures = JsonValue::Array();
  for (const TextureNode &node : content.textures) {
    JsonValue entry = JsonValue::Object();
    (void)entry.Set("path", JsonValue(std::string_view(node.path)));
    (void)entry.Set("position", Point(node.position));
    (void)textures.Push(std::move(entry));
  }
  JsonValue document = JsonValue::Object();
  (void)document.Set("schema_version", JsonValue(kVersion));
  (void)document.Set("material", Point(content.material));
  (void)document.Set("textures", std::move(textures));
  return document;
}

VoidResult ReadMaterialPlaces(JsonView document, MaterialContent &content) {
  const std::optional<JsonView> version = document.Find("schema_version");
  if (!version || version->AsU64().value_or(0u) != kVersion) {
    return std::unexpected(
        Error{ErrorCategory::UnsupportedFormat, "the positions are of another version"});
  }
  if (const auto material = document.Find("material")) {
    content.material = PointOf(*material, content.material);
  }
  if (const auto textures = document.Find("textures"); textures && textures->IsArray()) {
    for (u64 i = 0u; i < textures->Size() && content.textures.size() < kMaxTextures; ++i) {
      const auto path = textures->At(i).Find("path");
      const auto position = textures->At(i).Find("position");
      const std::string_view name = path ? path->AsString().value_or("") : "";
      if (!name.empty() && position) {
        AddTexture(content, name, PointOf(*position, content.material + kColumn));
      }
    }
  }
  AddMissingNodes(content);
  return {};
}

Result<std::string> WriteMaterialText(const gfx_3d::MaterialAsset &material,
                                      const gfx_3d::MaterialAsset &opened,
                                      std::string_view before) {
  MOSAIC_TRY_ASSIGN(JsonValue written, gfx_3d::WriteMaterialAsset(material));
  if (auto old = JsonValue::Parse(before); old && old->IsObject()) {
    MOSAIC_TRY_ASSIGN(const JsonValue unchanged, gfx_3d::WriteMaterialAsset(opened));
    written.View().ForEachMember([&](std::string_view key, JsonView value) {
      const auto same = unchanged.Find(key);
      if (!same || same->Dump() != value.Dump()) {
        (void)old->Set(key, value.Clone());
      }
    });
    return old->Dump(2) + "\n";
  }
  return written.Dump(2) + "\n";
}

} // namespace mosaic::editor
