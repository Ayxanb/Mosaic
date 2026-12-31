#pragma once

#include <algorithm>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <mosaic/base/error.hpp>
#include <mosaic/base/json.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/world.hpp>

namespace mosaic::editor {

[[nodiscard]] inline Error Invalid(std::string message) {
  return Error{ErrorCategory::InvalidArgument, std::move(message)};
}

[[nodiscard]] inline std::string Utf8(const std::filesystem::path &path) {
  const auto text = path.u8string();
  return std::string(text.begin(), text.end());
}

[[nodiscard]] inline std::string ForwardSlashes(std::string_view text) {
  std::string out(text);
  std::ranges::replace(out, '\\', '/');
  return out;
}

/// Leaves `out` as it is when the member is missing or has another type.
inline void ReadString(JsonView object, std::string_view key, std::string &out) {
  if (const auto member = object.Find(key)) {
    if (const auto text = member->AsString())
      out = *text;
  }
}

/// The strings of an array member; `out` stays as it is without one.
inline void ReadStrings(JsonView object, std::string_view key, std::vector<std::string> &out) {
  const auto member = object.Find(key);
  if (!member || !member->IsArray())
    return;
  out.clear();
  for (u64 i = 0u; i < member->Size(); ++i) {
    if (const auto text = member->At(i).AsString())
      out.emplace_back(*text);
  }
}

/// `entity` as a key of hash maps and sets.
[[nodiscard]] constexpr u64 EntityKey(ecs::Entity entity) noexcept {
  return (static_cast<u64>(entity.index) << 32u) | entity.version;
}

/// The live parent of `entity`, or InvalidEntity.
[[nodiscard]] inline ecs::Entity ParentOf(const ecs::World &world, ecs::Entity entity) noexcept {
  const auto *links = world.TryGetConst<ecs::HierarchyComponent>(entity);
  return links != nullptr && world.IsValid(links->parent) ? links->parent : ecs::InvalidEntity;
}

} // namespace mosaic::editor
