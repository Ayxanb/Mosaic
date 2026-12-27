#pragma once

#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

#include <mosaic/assets/async_asset_loader.hpp>
#include <mosaic/base/defines.hpp>

#include "modules/editor_assets/asset_library.hpp"
#include "modules/editor_assets/byte_cache.hpp"
#include "modules/editor_assets/mesh_view.hpp"

namespace mosaic::editor {

/// Small pictures of textures and meshes. Files are read on background jobs; each frame a limited
/// amount is uploaded and at most one mesh is rendered. Main thread only.
class Thumbnails {
public:
  static constexpr u32 kSide = 128u;
  static constexpr u64 kCacheBytes = 64u * 1024u * 1024u;
  static constexpr u64 kUploadBytesPerFrame = 1024u * 1024u;

  /// Both must outlive the object.
  Thumbnails(TextureUploads &uploads, MeshStudio &studio);
  Thumbnails(const Thumbnails &) = delete;
  Thumbnails &operator=(const Thumbnails &) = delete;
  ~Thumbnails();

  /// What to show for a texture or mesh file, if it is there: a bindless slot with its size in
  /// pixels. Asking for a file that has none yet starts reading it; a file no longer asked for in a
  /// frame is not read.
  struct Image {
    u32 slot = 0u;
    u32 width = 0u;
    u32 height = 0u;
  };
  [[nodiscard]] std::optional<Image> Want(const AssetSnapshot &snapshot, const AssetFile &file);
  /// Call once per frame after the Want calls, between BeginFrame and EndFrame. Flushes the
  /// uploads.
  void Update(gfx::FrameBuilder &frame, const glm::vec3 &background);
  /// Call once per frame, outside BeginFrame and EndFrame.
  void Age(f32 delta_seconds) noexcept;
  /// Drops what is known of a changed file; "*" drops everything.
  void Forget(std::string_view path);

private:
  struct Entry {
    rhi::TextureHandle texture{}; // none for a file that could not be shown
    Image image{};
  };
  struct Loaded {
    std::string path;
    Picture picture{};
    std::shared_ptr<const MeshData> mesh{};
  };
  struct Request {
    assets::AsyncRequestId id = assets::kInvalidAsyncRequest;
    u64 asked = 0u; // the last frame a Want asked
  };

  void Store(const std::string &path, const Entry &entry, u64 bytes);
  void Fail(const std::string &path);
  void Upload(gfx::FrameBuilder &frame);
  [[nodiscard]] VoidResult RenderMesh(gfx::FrameBuilder &frame, const std::string &path,
                                      const MeshData &data, const glm::vec3 &background);
  void Release(const Entry &entry);

  TextureUploads &uploads_;
  MeshStudio &studio_;
  assets::AsyncAssetLoader loader_{};
  ByteCache<Entry> cache_{kCacheBytes};
  std::unordered_map<std::string, Request> requests_{};
  std::deque<Loaded> loaded_{};
  std::optional<SceneView> view_{};
  std::unique_ptr<MeshModel> model_{}; // drawn by the frame in flight
  std::vector<rhi::TextureHandle> deferred_destroy_{};
  std::vector<rhi::TextureHandle> retire_next_{};
  u64 frame_ = 1u;
};

} // namespace mosaic::editor
