#pragma once

#include <algorithm>
#include <array>
#include <string_view>

#include <mosaic/base/defines.hpp>

namespace mosaic::editor {

/// Name of the ImGui drag and drop payload that carries one asset. Its data is the asset's virtual
/// path with the terminating null.
inline constexpr char kAssetPayload[] = "editor.asset";

/// What a file holds, as far as its name tells.
enum class AssetKind : u8 {
  Mesh,
  Texture,
  Scene,
  Prefab,
  Shader,
  Sound,
  Material,
  AnimGraph,
  Code,
  Other
};

inline constexpr u32 kAssetKindCount = 10u;

[[nodiscard]] constexpr std::string_view AssetKindName(AssetKind kind) noexcept {
  constexpr std::array<std::string_view, kAssetKindCount> kNames{
      "Mesh",  "Texture",  "Scene",     "Prefab", "Shader",
      "Sound", "Material", "AnimGraph", "Code",   "Other"};
  return kNames[static_cast<size_t>(kind)];
}

/// The text after the last dot of the file name, without the dot; empty when there is none.
[[nodiscard]] constexpr std::string_view AssetExtension(std::string_view path) noexcept {
  const std::string_view name = path.substr(path.rfind('/') + 1u);
  const size_t dot = name.rfind('.');
  return dot == std::string_view::npos || dot == 0u ? std::string_view{} : name.substr(dot + 1u);
}

/// Compares ASCII letters without case.
[[nodiscard]] constexpr bool EqualsIgnoringCase(std::string_view a, std::string_view b) noexcept {
  const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
  return std::ranges::equal(a, b, [&](char x, char y) { return lower(x) == lower(y); });
}

[[nodiscard]] constexpr AssetKind KindOfPath(std::string_view path) noexcept {
  const std::string_view name = path.substr(path.rfind('/') + 1u);
  if (EqualsIgnoringCase(name, "CMakeLists.txt")) {
    return AssetKind::Code;
  }
  const std::string_view extension = AssetExtension(path);
  const auto is_any = [&](auto... names) { return (EqualsIgnoringCase(extension, names) || ...); };
  if (is_any("glb", "gltf", "obj", "fbx")) {
    return AssetKind::Mesh;
  }
  if (is_any("png", "jpg", "jpeg", "tga", "bmp", "hdr", "psd", "gif", "dds", "ktx2")) {
    return AssetKind::Texture;
  }
  if (is_any("wav", "ogg", "mp3", "flac")) {
    return AssetKind::Sound;
  }
  if (is_any("slang")) {
    return AssetKind::Shader;
  }
  if (is_any("animgraph")) {
    return AssetKind::AnimGraph;
  }
  if (is_any("cpp", "hpp", "h", "c", "cc", "cxx", "hh", "hxx", "inl", "ixx", "cppm", "cmake")) {
    return AssetKind::Code;
  }
  // Scenes, prefabs and materials are JSON files told apart by the name before the extension.
  if (is_any("json")) {
    const std::string_view stem = path.substr(0u, path.size() - 5u);
    if (EqualsIgnoringCase(AssetExtension(stem), "scene")) {
      return AssetKind::Scene;
    }
    if (EqualsIgnoringCase(AssetExtension(stem), "prefab")) {
      return AssetKind::Prefab;
    }
    if (EqualsIgnoringCase(AssetExtension(stem), "mat")) {
      return AssetKind::Material;
    }
  }
  return AssetKind::Other;
}

} // namespace mosaic::editor
