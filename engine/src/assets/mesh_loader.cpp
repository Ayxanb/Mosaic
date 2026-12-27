/* Public mesh and clip entry points: glTF goes to the runtime loader, every
   other source format to the development-only importer. */

#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/mesh_loader.hpp>
#include <mosaic/base/path_arg.hpp>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "mesh_import_internal.hpp"

namespace mosaic::assets {
namespace {

[[nodiscard]] std::string ToLowerAscii(std::string_view text) {
  std::string out(text);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

[[nodiscard]] std::string ExtensionOf(std::string_view path) {
  const size_t dot = path.rfind('.');
  const size_t slash = path.find_last_of("/\\");
  if (dot == std::string_view::npos || (slash != std::string_view::npos && dot < slash)) {
    return {};
  }
  return ToLowerAscii(path.substr(dot + 1u));
}

[[nodiscard]] bool IsGltfExtension(std::string_view ext) noexcept {
  return ext == "glb" || ext == "gltf";
}

[[nodiscard]] bool HasGlbMagic(std::span<const u8> bytes) noexcept {
  return bytes.size() >= 4u && bytes[0] == 'g' && bytes[1] == 'l' && bytes[2] == 'T' &&
         bytes[3] == 'F';
}

[[nodiscard]] std::unexpected<Error> Invalid(std::string message) {
  return std::unexpected(Error{ErrorCategory::InvalidArgument, std::move(message)});
}

#if !(defined(MOSAIC_HAS_ASSIMP) && MOSAIC_HAS_ASSIMP)
[[nodiscard]] std::unexpected<Error> NoImporter() {
  return std::unexpected(
      Error{ErrorCategory::UnsupportedFormat,
            "Only .glb/.gltf load without MOSAIC_ENABLE_IMPORTERS; convert the source asset"});
}
#endif

/* Mounts the directory holding `path_utf8` so that the files a mesh names resolve
   with the same containment rules as pack assets. */
struct FileSource {
  Assets assets;
  std::string name;

  [[nodiscard]] VoidResult Open(std::string_view path_utf8) {
    const auto path = PathFromUtf8<std::filesystem::path>(path_utf8);
    name = PathArg(path.filename()).Utf8();
    std::string root(PathArg(path.parent_path()).Utf8());
    if (root.empty()) {
      root = ".";
    }
    return assets.MountDirectory("mesh_source", root);
  }
};

} /* namespace */

Result<LoadedMesh> LoadMeshFromMemory(std::span<const u8> bytes,
                                      std::string_view format_hint) noexcept {
  if (bytes.empty()) {
    return Invalid("LoadMeshFromMemory: input byte buffer is empty");
  }
  if (!format_hint.empty() && format_hint.front() == '.') {
    format_hint.remove_prefix(1);
  }
  if (HasGlbMagic(bytes) || IsGltfExtension(ToLowerAscii(format_hint))) {
    return detail::LoadGltfMesh(bytes, {});
  }
#if defined(MOSAIC_HAS_ASSIMP) && MOSAIC_HAS_ASSIMP
  return detail::ImportMeshFromMemory(bytes, format_hint, {});
#else
  return NoImporter();
#endif
}

Result<LoadedMesh> LoadMesh(const Assets &assets, std::string_view virtual_path) noexcept {
  MOSAIC_TRY_ASSIGN(const std::vector<u8> bytes, assets.ReadBytes(virtual_path));
  const std::string ext = ExtensionOf(virtual_path);
  const size_t slash = virtual_path.rfind('/');
  const std::string_view dir =
      slash == std::string_view::npos ? std::string_view{} : virtual_path.substr(0, slash);
  if (!IsGltfExtension(ext)) {
#if defined(MOSAIC_HAS_ASSIMP) && MOSAIC_HAS_ASSIMP
    if (!HasGlbMagic(bytes)) {
      return detail::ImportMeshFromMemory(bytes, ext, {&assets, dir});
    }
#endif
    return LoadMeshFromMemory(bytes, ext);
  }
  return detail::LoadGltfMesh(bytes, {&assets, dir});
}

Result<LoadedMesh> LoadMeshFromFile(std::string_view path_utf8) noexcept {
  if (path_utf8.empty()) {
    return Invalid("LoadMeshFromFile: path is empty");
  }
  FileSource source;
  MOSAIC_TRY(source.Open(path_utf8));
  return LoadMesh(source.assets, source.name);
}

Result<std::vector<AnimationClip>>
LoadAnimationClipsFromMemory(std::span<const u8> bytes,
                             const SkeletonAsset &target_skeleton) noexcept {
  if (bytes.empty()) {
    return Invalid("LoadAnimationClipsFromMemory: input byte buffer is empty");
  }
  return detail::LoadGltfClips(bytes, target_skeleton, {});
}

Result<std::vector<AnimationClip>>
LoadAnimationClips(const Assets &assets, std::string_view virtual_path,
                   const SkeletonAsset &target_skeleton) noexcept {
  MOSAIC_TRY_ASSIGN(const std::vector<u8> bytes, assets.ReadBytes(virtual_path));
  const std::string ext = ExtensionOf(virtual_path);
  if (!IsGltfExtension(ext)) {
#if defined(MOSAIC_HAS_ASSIMP) && MOSAIC_HAS_ASSIMP
    return detail::ImportClipsFromMemory(bytes, ext, target_skeleton);
#else
    return NoImporter();
#endif
  }
  const size_t slash = virtual_path.rfind('/');
  const std::string_view dir =
      slash == std::string_view::npos ? std::string_view{} : virtual_path.substr(0, slash);
  return detail::LoadGltfClips(bytes, target_skeleton, {&assets, dir});
}

Result<std::vector<AnimationClip>>
LoadAnimationClipsFromFile(std::string_view path_utf8,
                           const SkeletonAsset &target_skeleton) noexcept {
  if (path_utf8.empty()) {
    return Invalid("LoadAnimationClipsFromFile: path is empty");
  }
  FileSource source;
  MOSAIC_TRY(source.Open(path_utf8));
  return LoadAnimationClips(source.assets, source.name, target_skeleton);
}

} /* namespace mosaic::assets */
