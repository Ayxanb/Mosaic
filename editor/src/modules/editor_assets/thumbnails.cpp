#include "modules/editor_assets/thumbnails.hpp"

#include <utility>

#include "modules/editor_assets/log.hpp"

namespace mosaic::editor {

namespace {

constexpr u32 kMeshSide = 2u * Thumbnails::kSide; // drawn larger, so that edges stay smooth
constexpr u64 kFailedBytes = 256u;                // keeps failures from filling the cache unnoticed

[[nodiscard]] u64 Bytes(const Picture &picture) noexcept {
  u64 bytes = 0u;
  for (const assets::TextureMipLevel &level : picture.mips) {
    bytes += level.data.size();
  }
  return bytes;
}

} // namespace

Thumbnails::Thumbnails(TextureUploads &uploads, MeshStudio &studio)
    : uploads_(uploads), studio_(studio) {
  loader_.Initialize(2u);
}

Thumbnails::~Thumbnails() {
  loader_.Shutdown();
  for (const Entry &entry : cache_.Clear()) {
    Release(entry);
  }
  for (const rhi::TextureHandle handle : retire_next_) {
    (void)uploads_.Device().Destroy(handle);
  }
  for (const rhi::TextureHandle handle : deferred_destroy_) {
    (void)uploads_.Device().Destroy(handle);
  }
}

std::optional<Thumbnails::Image> Thumbnails::Want(const AssetSnapshot &snapshot,
                                                  const AssetFile &file) {
  if (file.kind != AssetKind::Texture && file.kind != AssetKind::Mesh) {
    return std::nullopt;
  }
  if (const Entry *entry = cache_.Find(file.path)) {
    return entry->texture ? std::optional(entry->image) : std::nullopt;
  }
  if (const auto found = requests_.find(file.path); found != requests_.end()) {
    found->second.asked = frame_;
    return std::nullopt;
  }
  const bool mesh = file.kind == AssetKind::Mesh;
  const assets::AsyncRequestId id = loader_.RequestTyped<std::shared_ptr<Loaded>>(
      file.path,
      [content = snapshot.content, mesh](std::string_view path) -> Result<std::shared_ptr<Loaded>> {
        auto loaded = std::make_shared<Loaded>(Loaded{.path = std::string(path)});
        if (mesh) {
          MOSAIC_TRY_ASSIGN(loaded->mesh, LoadMeshData(*content, path));
        } else {
          MOSAIC_TRY_ASSIGN(loaded->picture, LoadPicture(*content, path));
          Shrink(loaded->picture, kSide);
          loaded->picture.mips.resize(1u);
        }
        return loaded;
      },
      [this](std::string_view path, Result<std::shared_ptr<Loaded>> result) {
        requests_.erase(std::string(path));
        if (result) {
          loaded_.push_back(std::move(**result));
        } else {
          MOSAIC_LOG_WARN(LogAssets, "No thumbnail of '{}': {}", path, result.error().message);
          Fail(std::string(path));
        }
      });
  if (id != assets::kInvalidAsyncRequest) {
    requests_.emplace(file.path, Request{.id = id, .asked = frame_});
  }
  return std::nullopt;
}

void Thumbnails::Age(f32 delta_seconds) noexcept {
  if (view_) {
    view_->Age(delta_seconds);
  }
}

void Thumbnails::Update(gfx::FrameBuilder &frame, const glm::vec3 &background) {
  for (const rhi::TextureHandle handle : retire_next_) {
    (void)uploads_.Device().Destroy(handle);
  }
  retire_next_.clear();
  // The mesh of the last frame has been submitted; the device keeps it while the GPU needs it.
  model_.reset();
  std::erase_if(requests_, [&](const auto &request) {
    if (request.second.asked == frame_) {
      return false;
    }
    loader_.Cancel(request.second.id);
    return true;
  });
  ++frame_;
  loader_.PollCompletions(8u);

  u64 uploaded = 0u;
  while (!loaded_.empty() && uploaded < kUploadBytesPerFrame) {
    Loaded &next = loaded_.front();
    if (next.mesh) {
      if (model_) {
        break; // one mesh per frame
      }
      if (const VoidResult rendered = RenderMesh(frame, next.path, *next.mesh, background);
          !rendered) {
        MOSAIC_LOG_WARN(LogAssets, "No thumbnail of '{}': {}", next.path, rendered.error().message);
        Fail(next.path);
      }
    } else if (const auto texture = uploads_.Add(next.picture.format, next.picture.mips)) {
      const assets::TextureMipLevel &level = next.picture.mips.front();
      uploaded += Bytes(next.picture);
      Store(
          next.path,
          {.texture = texture->handle, .image = {texture->sampled_slot, level.width, level.height}},
          Bytes(next.picture));
    } else {
      MOSAIC_LOG_WARN(LogAssets, "No thumbnail of '{}': {}", next.path, texture.error().message);
      Fail(next.path);
    }
    loaded_.pop_front();
  }
  if (const VoidResult flushed = uploads_.Flush(); !flushed) {
    MOSAIC_LOG_ERROR(LogAssets, "Asset uploads failed: {}", flushed.error().message);
  }
  retire_next_.insert(retire_next_.end(), deferred_destroy_.begin(), deferred_destroy_.end());
  deferred_destroy_.clear();
}

VoidResult Thumbnails::RenderMesh(gfx::FrameBuilder &frame, const std::string &path,
                                  const MeshData &data, const glm::vec3 &background) {
  MOSAIC_TRY_ASSIGN(const SceneViewShared *shared, studio_.Shared());
  if (!view_) {
    view_.emplace(*shared, "AssetThumbnail");
  }
  MOSAIC_TRY_ASSIGN(model_, studio_.Build(data));
  rhi::RhiDevice &device = uploads_.Device();
  MOSAIC_TRY_ASSIGN(const rhi::BoundTexture texture,
                    device.CreateBoundTexture(
                        {.format = rhi::Format::R8G8B8A8_UNORM,
                         .width = kMeshSide,
                         .height = kMeshSide,
                         .usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                         .debug_name = "AssetThumbnail"}));
  const gfx::GraphHandle picture =
      frame.ImportTexture("AssetThumbnailTarget", texture.handle, rhi::Format::R8G8B8A8_UNORM,
                          kMeshSide, kMeshSide, texture.sampled_slot);
  if (VoidResult added = MeshStudio::Render(frame, *view_, picture, *model_, {}, background);
      !added) {
    (void)device.Destroy(texture.handle);
    return added;
  }
  // The graph knows the texture for this frame only, so it is left ready for the UI here.
  frame.AddPass("AssetThumbnailDone")
      .Write(picture, rhi::ImageLayout::ColorAttachment, rhi::PipelineStage::ColorOutput)
      .Execute([handle = texture.handle](gfx::RenderPassCtx &ctx) {
        return ctx.encoder.Barrier(rhi::TextureBarrier{
            .texture = handle,
            .before = {rhi::PipelineStage::ColorOutput, rhi::AccessFlags::ColorWrite},
            .after = {rhi::PipelineStage::FragmentShader, rhi::AccessFlags::ShaderRead},
            .old_layout = rhi::ImageLayout::ColorAttachment,
            .new_layout = rhi::ImageLayout::ShaderReadOnly});
      });
  Store(path, {.texture = texture.handle, .image = {texture.sampled_slot, kMeshSide, kMeshSide}},
        u64{4u} * kMeshSide * kMeshSide);
  return {};
}

void Thumbnails::Store(const std::string &path, const Entry &entry, u64 bytes) {
  for (const Entry &left : cache_.Insert(path, entry, bytes)) {
    Release(left);
  }
}

void Thumbnails::Fail(const std::string &path) { Store(path, {}, kFailedBytes); }

void Thumbnails::Release(const Entry &entry) {
  if (entry.texture) {
    deferred_destroy_.push_back(entry.texture);
  }
}

void Thumbnails::Forget(std::string_view path) {
  const auto matches = [&](std::string_view other) { return path == "*" || path == other; };
  std::erase_if(requests_, [&](const auto &request) {
    if (!matches(request.first)) {
      return false;
    }
    loader_.Cancel(request.second.id);
    return true;
  });
  std::erase_if(loaded_, [&](const Loaded &loaded) { return matches(loaded.path); });
  if (path == "*") {
    for (const Entry &entry : cache_.Clear()) {
      Release(entry);
    }
  } else if (const auto entry = cache_.Erase(path)) {
    Release(*entry);
  }
}

} // namespace mosaic::editor
