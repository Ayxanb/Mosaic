#include <mosaic/gfx_2d/scene_2d_assets.hpp>

#include <algorithm>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/async_asset_loader.hpp>
#include <mosaic/assets/texture_loader.hpp>
#include <mosaic/base/hash.hpp>
#include <mosaic/base/logging.hpp>
#include <mosaic/gfx/staging_uploader.hpp>
#include <mosaic/gfx/texture_utils.hpp>

namespace mosaic::gfx_2d {

namespace {

MOSAIC_LOG_CATEGORY(LogScene2D, "Scene2D", ::mosaic::logging::Priority::Info);

/* Loading while request is set. A failed reload keeps what was there before. */
template <typename T> struct Entry {
  assets::AsyncRequestId request = assets::kInvalidAsyncRequest;
  std::optional<Error> error{};
  T value{};
};

[[nodiscard]] Result<std::unique_ptr<assets::DecodedTexture>> Decode(const Assets &assets,
                                                                     std::string_view path) {
  MOSAIC_TRY_ASSIGN(const std::vector<u8> bytes, assets.ReadBytes(path));
  MOSAIC_TRY_ASSIGN(assets::DecodedTexture texture, assets::DecodeTextureFromMemory(bytes, true));
  return std::make_unique<assets::DecodedTexture>(std::move(texture));
}

} /* namespace */

struct Scene2DAssets::Impl {
  Impl(rhi::RhiDevice &gpu, const Assets &content) : device(gpu), assets(content) {}
  Impl(const Impl &) = delete;
  Impl &operator=(const Impl &) = delete;
  ~Impl() {
    Clear();
    if (sampler) {
      (void)device.Destroy(sampler);
    }
  }

  template <typename T> void Fail(Entry<T> &entry, std::string_view path, Error error) {
    MOSAIC_LOG_ERROR(LogScene2D, "'{}' did not load: {}", path, error.message);
    entry.error = std::move(error);
  }

  /* The payloads are move-only, so that a reload does not join the read that it replaces. */
  template <typename T, typename Payload, typename ReadFn, typename UseFn>
  void Request(const std::string &path, Entry<T> &entry, ReadFn read, UseFn use) {
    if (entry.request != assets::kInvalidAsyncRequest) {
      (void)loader.Cancel(entry.request);
    }
    entry.error.reset();
    entry.request = loader.RequestTyped<Payload>(
        path, std::move(read),
        [this, &path, &entry, use = std::move(use)](std::string_view, Result<Payload> loaded) {
          entry.request = assets::kInvalidAsyncRequest;
          VoidResult used =
              loaded ? use(**loaded) : VoidResult(std::unexpected(std::move(loaded).error()));
          if (!used) {
            Fail(entry, path, std::move(used).error());
          }
        });
    if (entry.request == assets::kInvalidAsyncRequest) {
      Fail(entry, path, Error{ErrorCategory::OutOfMemory, "Too many files are being loaded"});
    }
  }

  void RequestTexture(const std::string &path, Entry<gfx::GpuTexture2D> &entry) {
    using Payload = std::unique_ptr<assets::DecodedTexture>;
    Request<gfx::GpuTexture2D, Payload>(
        path, entry, [this](std::string_view file) { return Decode(assets, file); },
        [this, &entry](const assets::DecodedTexture &decoded) -> VoidResult {
          MOSAIC_TRY_ASSIGN(rhi::CommandEncoder encoder,
                            device.BeginCommands(rhi::QueueType::Graphics));
          MOSAIC_TRY_ASSIGN(gfx::GpuTexture2D texture,
                            gfx::UploadDecodedTexture2D(device, uploader, encoder, decoded));
          if (auto submitted = uploader.Submit(device, std::move(encoder)); !submitted) {
            gfx::DestroyTexture2D(device, texture);
            return std::unexpected(std::move(submitted).error());
          }
          gfx::DestroyTexture2D(device, entry.value);
          entry.value = texture;
          return {};
        });
  }

  void RequestFont(const std::string &path, Entry<std::unique_ptr<gfx::FontAtlas>> &entry) {
    using Payload = std::unique_ptr<std::vector<u8>>;
    Request<std::unique_ptr<gfx::FontAtlas>, Payload>(
        path, entry,
        [this](std::string_view file) -> Result<Payload> {
          MOSAIC_TRY_ASSIGN(std::vector<u8> bytes, assets.ReadBytes(file));
          return std::make_unique<std::vector<u8>>(std::move(bytes));
        },
        [this, &entry](const std::vector<u8> &bytes) -> VoidResult {
          MOSAIC_TRY_ASSIGN(gfx::FontAtlas atlas, gfx::FontAtlas::CreateFromTtfMemory(bytes));
          MOSAIC_TRY(atlas.BindDevice(device));
          entry.value = std::make_unique<gfx::FontAtlas>(std::move(atlas));
          return {};
        });
  }

  void Clear() {
    /* Waits for running loads, which read `assets`; no callback runs after it. */
    loader.Shutdown();
    for (auto &[path, texture] : textures) {
      gfx::DestroyTexture2D(device, texture.value);
    }
    textures.clear();
    fonts.clear();
  }

  rhi::RhiDevice &device;
  const Assets &assets;
  gfx::StagingUploader uploader{};
  rhi::SamplerHandle sampler{};
  u32 sampler_slot = 0u;
  /* Callbacks hold references to the nodes, which do not move. */
  base::StringMap<Entry<gfx::GpuTexture2D>> textures{};
  base::StringMap<Entry<std::unique_ptr<gfx::FontAtlas>>> fonts{};
  assets::AsyncAssetLoader loader{};
};

Scene2DAssets::Scene2DAssets(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}
Scene2DAssets::Scene2DAssets(Scene2DAssets &&) noexcept = default;
Scene2DAssets &Scene2DAssets::operator=(Scene2DAssets &&) noexcept = default;
Scene2DAssets::~Scene2DAssets() = default;

Result<Scene2DAssets> Scene2DAssets::Create(rhi::RhiDevice &device, const Assets &assets) {
  auto impl = std::make_unique<Impl>(device, assets);
  MOSAIC_TRY_ASSIGN(impl->uploader, gfx::StagingUploader::Create(device));
  MOSAIC_TRY_ASSIGN(impl->sampler, gfx::CreateLinearClampSampler(device));
  MOSAIC_TRY_ASSIGN(impl->sampler_slot, device.GetBindlessIndex(impl->sampler));
  impl->loader.Initialize();
  return Scene2DAssets(std::move(impl));
}

VoidResult Scene2DAssets::Update() {
  impl_->uploader.Reclaim(impl_->device);
  (void)impl_->loader.PollCompletions();
  return {};
}

Texture2DRef Scene2DAssets::Texture(std::string_view path) {
  if (path.empty()) {
    return {};
  }
  auto it = impl_->textures.find(path);
  if (it == impl_->textures.end()) {
    it = impl_->textures.try_emplace(std::string(path)).first;
    impl_->RequestTexture(it->first, it->second);
  }
  const gfx::GpuTexture2D &texture = it->second.value;
  return {.slot = texture.bindless_slot, .width = texture.width, .height = texture.height};
}

gfx::FontAtlas *Scene2DAssets::Font(std::string_view path) {
  if (path.empty()) {
    return nullptr;
  }
  auto it = impl_->fonts.find(path);
  if (it == impl_->fonts.end()) {
    it = impl_->fonts.try_emplace(std::string(path)).first;
    impl_->RequestFont(it->first, it->second);
  }
  return it->second.value.get();
}

u32 Scene2DAssets::SamplerSlot() const noexcept { return impl_->sampler_slot; }

u32 Scene2DAssets::PendingCount() const noexcept {
  const auto pending = [](const auto &entry) {
    return entry.second.request != assets::kInvalidAsyncRequest;
  };
  return static_cast<u32>(std::ranges::count_if(impl_->textures, pending) +
                          std::ranges::count_if(impl_->fonts, pending));
}

const Error *Scene2DAssets::LoadError(std::string_view path) const {
  if (const auto it = impl_->textures.find(path); it != impl_->textures.end() && it->second.error) {
    return &*it->second.error;
  }
  if (const auto it = impl_->fonts.find(path); it != impl_->fonts.end() && it->second.error) {
    return &*it->second.error;
  }
  return nullptr;
}

void Scene2DAssets::Reload(std::string_view path) {
  if (const auto it = impl_->textures.find(path); it != impl_->textures.end()) {
    impl_->RequestTexture(it->first, it->second);
  }
  if (const auto it = impl_->fonts.find(path); it != impl_->fonts.end()) {
    impl_->RequestFont(it->first, it->second);
  }
}

void Scene2DAssets::Clear() {
  impl_->Clear();
  impl_->loader.Initialize(); /* what is drawn next is loaded again */
}

VoidResult Scene2DAssets::FlushFonts(rhi::CommandEncoder &encoder) {
  for (auto &[path, font] : impl_->fonts) {
    if (font.value && font.value->HasDirtyRects()) {
      MOSAIC_TRY(font.value->FlushToGpu(impl_->device, impl_->uploader, encoder));
    }
  }
  return {};
}

void Scene2DAssets::Track(gfx::FrameBuilder &frame) { impl_->uploader.Track(frame); }

} /* namespace mosaic::gfx_2d */
