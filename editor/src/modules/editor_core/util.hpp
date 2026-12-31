#pragma once

#include <algorithm>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>

#include <mosaic/base/error.hpp>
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

/// The live parent of `entity`, or InvalidEntity.
[[nodiscard]] inline ecs::Entity ParentOf(const ecs::World &world, ecs::Entity entity) noexcept {
  const auto *links = world.TryGetConst<ecs::HierarchyComponent>(entity);
  return links != nullptr && world.IsValid(links->parent) ? links->parent : ecs::InvalidEntity;
}

} // namespace mosaic::editor
