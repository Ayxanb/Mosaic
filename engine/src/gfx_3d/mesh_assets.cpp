#include <mosaic/gfx_3d/mesh_assets.hpp>

#include <algorithm>
#include <array>
#include <limits>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/async_asset_loader.hpp>
#include <mosaic/assets/mesh_loader.hpp>
#include <mosaic/assets/mesh_lods.hpp>
#include <mosaic/assets/procedural_mesh.hpp>
#include <mosaic/assets/texture_loader.hpp>
#include <mosaic/base/hash.hpp>
#include <mosaic/gfx_3d/ecs_render_sync.hpp>
#include <mosaic/gfx/staging_uploader.hpp>
#include <mosaic/gfx/texture_utils.hpp>

#include "gfx_3d_log.hpp"

namespace mosaic::gfx_3d {

namespace {

constexpr std::string_view kShapePrefix = "shape:";

/* What a worker makes of a mesh file: one mesh for each submesh, and textures with their mips, so
   that the main thread only has to copy. */
struct DecodedMaterial {
  GpuMaterial values{};
  std::optional<assets::DecodedTexture> albedo{};
  std::optional<assets::DecodedTexture> normal{};
  std::optional<assets::DecodedTexture> orm{};
};

struct DecodedModel {
  std::vector<assets::LoadedMesh> parts{};
  std::vector<std::vector<assets::MeshLodRange>> part_lods{};
  std::vector<u32> part_materials{};
  std::vector<DecodedMaterial> materials{};
};

[[nodiscard]] assets::DecodedTexture WithMips(assets::DecodedImage image, bool srgb) {
  assets::DecodedTexture texture{.width = image.width,
                                 .height = image.height,
                                 .format = srgb ? assets::TextureFormat::Rgba8Srgb
                                                : assets::TextureFormat::Rgba8Unorm};
  for (assets::MipLevel &mip : assets::GenerateMipChainRgba8(image, srgb)) {
    texture.mips.push_back({mip.width, mip.height, std::move(mip.pixels)});
  }
  return texture;
}

[[nodiscard]] Result<assets::DecodedTexture> DecodeTexture(const Assets &assets,
                                                           std::string_view path, bool srgb) {
  MOSAIC_TRY_ASSIGN(const std::vector<u8> bytes, assets.ReadBytes(path));
  auto texture = assets::DecodeTextureFromMemory(bytes, srgb);
  if (!texture) {
    return std::unexpected(std::move(texture).error().WithContext(path));
  }
  const bool rgba8 = texture->format == assets::TextureFormat::Rgba8Unorm ||
                     texture->format == assets::TextureFormat::Rgba8Srgb;
  if (rgba8 && texture->mips.size() == 1u && texture->layers == 1u && texture->faces == 1u) {
    return WithMips({.width = texture->width,
                     .height = texture->height,
                     .pixels = std::move(texture->mips[0].data)},
                    texture->format == assets::TextureFormat::Rgba8Srgb);
  }
  return texture;
}

[[nodiscard]] u64 ByteSize(const assets::DecodedTexture &texture) noexcept {
  u64 bytes = 0u;
  for (const assets::TextureMipLevel &mip : texture.mips) {
    bytes += mip.data.size();
  }
  return bytes;
}

[[nodiscard]] Result<assets::LoadedMesh> MakeShape(std::string_view name) {
  if (name == "box") {
    return assets::MakeBoxMesh();
  }
  if (name == "sphere") {
    return assets::MakeSphereMesh();
  }
  if (name == "cylinder") {
    return assets::MakeCylinderMesh();
  }
  if (name == "plane") {
    return assets::MakePlaneMesh(1.0f, 1.0f);
  }
  return std::unexpected(
      Error{ErrorCategory::InvalidArgument, "Unknown shape: " + std::string(name)});
}

/* The vertices and indices of one submesh, without the vertices that only others use. */
[[nodiscard]] Result<assets::LoadedMesh> ExtractSubMesh(const assets::LoadedMesh &mesh,
                                                        const assets::SubMesh &sub) {
  const u64 end = static_cast<u64>(sub.first_index) + sub.index_count;
  if (sub.index_count == 0u || end > mesh.indices.size()) {
    return std::unexpected(Error{ErrorCategory::ParseFailure, "Submesh without triangles"});
  }
  constexpr u32 kUnused = std::numeric_limits<u32>::max();
  assets::LoadedMesh part;
  part.indices.reserve(sub.index_count);
  std::vector<u32> remap(mesh.vertices.size(), kUnused);
  for (u64 i = sub.first_index; i < end; ++i) {
    const u32 vertex = mesh.indices[i];
    if (vertex >= remap.size()) {
      return std::unexpected(Error{ErrorCategory::ParseFailure, "Index past the vertices"});
    }
    if (remap[vertex] == kUnused) {
      remap[vertex] = static_cast<u32>(part.vertices.size());
      part.vertices.push_back(mesh.vertices[vertex]);
    }
    part.indices.push_back(remap[vertex]);
  }
  return part;
}

[[nodiscard]] Result<std::unique_ptr<DecodedModel>>
DecodeModel(const Assets &assets, std::string_view path, bool make_lods) {
  auto model = std::make_unique<DecodedModel>();
  const auto add_part = [&](assets::LoadedMesh part, u32 material, bool deforms) {
    model->part_lods.push_back(make_lods && !deforms ? assets::AppendMeshLods(part)
                                                     : std::vector<assets::MeshLodRange>{});
    model->parts.push_back(std::move(part));
    model->part_materials.push_back(material);
  };
  if (path.starts_with(kShapePrefix)) {
    MOSAIC_TRY_ASSIGN(assets::LoadedMesh shape, MakeShape(path.substr(kShapePrefix.size())));
    add_part(std::move(shape), 0u, false);
    model->materials.emplace_back();
    return model;
  }

  MOSAIC_TRY_ASSIGN(assets::LoadedMesh mesh, assets::LoadMesh(assets, path));
  for (assets::ImportedMaterial &imported : mesh.materials) {
    DecodedMaterial &material = model->materials.emplace_back();
    const std::array<f32, 4> &color = imported.base_color_factor;
    const std::array<f32, 3> &emissive = imported.emissive_factor;
    material.values.base_color = {color[0], color[1], color[2], color[3]};
    material.values.metallic = imported.metallic_factor;
    material.values.roughness = imported.roughness_factor;
    material.values.emissive_color = {emissive[0], emissive[1], emissive[2]};
    material.values.emissive_strength =
        std::ranges::any_of(emissive, [](f32 value) { return value > 0.0f; }) ? 1.0f : 0.0f;
    if (imported.albedo_image) {
      material.albedo = WithMips(std::move(*imported.albedo_image), true);
    }
    if (imported.normal_image) {
      material.normal = WithMips(std::move(*imported.normal_image), false);
    }
    if (imported.orm_image) {
      material.orm = WithMips(std::move(*imported.orm_image), false);
    }
  }
  if (model->materials.empty()) {
    model->materials.emplace_back();
  }

  const bool deforms = !mesh.skin_weights.empty();
  if (mesh.submeshes.empty()) {
    add_part(std::move(mesh), 0u, deforms);
    return model;
  }
  for (const assets::SubMesh &sub : mesh.submeshes) {
    auto part = ExtractSubMesh(mesh, sub);
    if (!part) {
      return std::unexpected(std::move(part).error().WithContext(path));
    }
    add_part(std::move(*part),
             sub.material_index < model->materials.size() ? sub.material_index : 0u, deforms);
  }
  return model;
}

/* One texture file in one color space. */
struct TextureKey {
  std::string path{};
  bool srgb = true;
  bool operator==(const TextureKey &) const = default;
};

struct TextureKeyHash {
  [[nodiscard]] size_t operator()(const TextureKey &key) const noexcept {
    return base::TransparentStringHash{}(key.path) * 2u + (key.srgb ? 1u : 0u);
  }
};

/* State of a file: loading while request is set. A failed reload keeps what was there before. */
struct FileState {
  assets::AsyncRequestId request = assets::kInvalidAsyncRequest;
  std::optional<Error> error{};
};

struct TextureEntry {
  FileState state{};
  gfx::GpuTexture2D texture{};
};

struct MaterialEntry {
  FileState state{};
  MaterialAsset asset{};
  MaterialHandle handle{};
  const std::string *path = nullptr;
  u64 named = 0u; /* the last Unload that found an entity naming it */
};

struct ModelEntry {
  FileState state{};
  std::vector<MeshHandle> parts{};
  std::vector<u32> part_materials{};
  std::vector<MaterialHandle> materials{};
  std::vector<gfx::GpuTexture2D> textures{};
  u64 named = 0u; /* the last Unload that found an entity naming it */

  [[nodiscard]] bool Loaded() const noexcept { return !parts.empty(); }
};

/* A RuntimeMesh on the GPU. It holds the geometry, whose address is its key, so that the address
   cannot come to mean another one. */
struct RuntimeEntry {
  std::shared_ptr<const assets::LoadedMesh> source{};
  MeshHandle mesh{}; /* invalid when there is nothing to draw */
  u64 used = 0u;     /* the last Update in which an entity was drawn with it */
};

/* Why geometry from a program cannot be drawn, or null. */
[[nodiscard]] const char *GeometryError(const assets::LoadedMesh &mesh) noexcept {
  constexpr size_t kMax = std::numeric_limits<u32>::max();
  if (mesh.vertices.size() > kMax || mesh.indices.size() > kMax) {
    return "it is too large";
  }
  if (mesh.indices.size() % 3u != 0u) {
    return "its indices are not whole triangles";
  }
  if (std::ranges::any_of(mesh.indices, [&](u32 index) { return index >= mesh.vertices.size(); })) {
    return "an index is past the vertices";
  }
  return nullptr;
}

/* The textures a material names, with the color space each is read in. */
[[nodiscard]] std::array<TextureKey, 5> TextureKeys(const MaterialAsset &material) {
  return {TextureKey{material.albedo_map, true}, TextureKey{material.normal_map, false},
          TextureKey{material.orm_map, false}, TextureKey{material.emissive_map, true},
          TextureKey{material.height_map, false}};
}

} /* namespace */

struct MeshAssets::Impl {
  /* Whose mesh a GpuScene slot holds, so that an entity that is already bound is recognized without
     a lookup by name. Pointers are to map nodes, which do not move. */
  struct MeshOwner {
    MeshHandle handle{};
    const std::string *path = nullptr;
    ModelEntry *model = nullptr;
    u32 submesh = 0u;
    RuntimeEntry *runtime = nullptr; /* instead of path and model */
  };

  struct Binding {
    MeshHandle mesh{};
    MaterialHandle material{};
  };

  Impl(rhi::RhiDevice &gpu, GpuScene &target, const Assets &content, MeshAssetsConfig limits)
      : device(gpu), scene(target), assets(content), config(limits) {}
  Impl(const Impl &) = delete;
  Impl &operator=(const Impl &) = delete;
  ~Impl() {
    Clear();
    if (sampler) {
      (void)device.Destroy(sampler);
    }
  }

  /* Runs `record` with an encoder of its own, so that what one file fails to record is dropped
     without the others. */
  template <typename RecordFn> [[nodiscard]] VoidResult Upload(RecordFn &&record) {
    MOSAIC_TRY_ASSIGN(rhi::CommandEncoder encoder, device.BeginCommands(rhi::QueueType::Graphics));
    MOSAIC_TRY(record(encoder));
    MOSAIC_TRY(uploader.Submit(device, std::move(encoder)));
    return {};
  }

  void Fail(FileState &state, std::string_view path, Error error) {
    MOSAIC_LOG_ERROR(logcat::LogRender3D, "'{}' did not load: {}", path, error.message);
    state.error = std::move(error);
  }

  /* Drops a load under way, whose callback then does not run. */
  void Cancel(FileState &state) {
    if (state.request != assets::kInvalidAsyncRequest) {
      (void)loader.Cancel(state.request);
    }
    state = {};
  }

  /* The loader joins requests for a path whose payload can be copied, and a reload must not join
     the read it replaces. So every payload here is a unique_ptr. */

  void RequestModel(const std::string &path, ModelEntry &entry) {
    Cancel(entry.state);
    entry.state.request = loader.RequestTyped<std::unique_ptr<DecodedModel>>(
        path,
        [this](std::string_view file) { return DecodeModel(assets, file, config.generate_lods); },
        [this, &path, &entry](std::string_view, Result<std::unique_ptr<DecodedModel>> model) {
          entry.state.request = assets::kInvalidAsyncRequest;
          if (!model) {
            Fail(entry.state, path, std::move(model).error());
            return;
          }
          if (auto uploaded = UploadModel(path, entry, **model); !uploaded) {
            Fail(entry.state, path, std::move(uploaded).error());
          }
        });
    CheckAccepted(entry.state, path);
  }

  void RequestMaterial(const std::string &path, MaterialEntry &entry) {
    Cancel(entry.state);
    entry.state.request = loader.RequestTyped<std::unique_ptr<MaterialAsset>>(
        path,
        [this](std::string_view file) -> Result<std::unique_ptr<MaterialAsset>> {
          MOSAIC_TRY_ASSIGN(MaterialAsset material, LoadMaterialAsset(assets, file));
          return std::make_unique<MaterialAsset>(std::move(material));
        },
        [this, &path, &entry](std::string_view, Result<std::unique_ptr<MaterialAsset>> material) {
          entry.state.request = assets::kInvalidAsyncRequest;
          if (!material) {
            Fail(entry.state, path, std::move(material).error());
            return;
          }
          entry.asset = std::move(**material);
          ApplyMaterial(entry);
        });
    CheckAccepted(entry.state, path);
  }

  void RequestTexture(const TextureKey &key, TextureEntry &entry) {
    Cancel(entry.state);
    entry.state.request = loader.RequestTyped<std::unique_ptr<assets::DecodedTexture>>(
        key.path,
        [this, srgb = key.srgb](
            std::string_view file) -> Result<std::unique_ptr<assets::DecodedTexture>> {
          MOSAIC_TRY_ASSIGN(assets::DecodedTexture texture, DecodeTexture(assets, file, srgb));
          return std::make_unique<assets::DecodedTexture>(std::move(texture));
        },
        [this, &key, &entry](std::string_view,
                             Result<std::unique_ptr<assets::DecodedTexture>> decoded) {
          entry.state.request = assets::kInvalidAsyncRequest;
          if (!decoded) {
            Fail(entry.state, key.path, std::move(decoded).error());
            return;
          }
          gfx::GpuTexture2D texture{};
          const auto uploaded = Upload([&](rhi::CommandEncoder &encoder) -> VoidResult {
            MOSAIC_TRY_ASSIGN(texture,
                              gfx::UploadDecodedTexture2D(device, uploader, encoder, **decoded));
            return {};
          });
          uploaded_bytes += ByteSize(**decoded);
          if (!uploaded) {
            gfx::DestroyTexture2D(device, texture);
            Fail(entry.state, key.path, uploaded.error());
            return;
          }
          gfx::DestroyTexture2D(device, entry.texture);
          entry.texture = texture;
          for (auto &[path, material] : materials) {
            if (std::ranges::contains(TextureKeys(material.asset), key)) {
              ApplyMaterial(material);
            }
          }
        });
    CheckAccepted(entry.state, key.path);
  }

  void CheckAccepted(FileState &state, std::string_view path) {
    if (state.request == assets::kInvalidAsyncRequest && !state.error) {
      Fail(state, path, Error{ErrorCategory::OutOfMemory, "Too many files are being loaded"});
    }
  }

  [[nodiscard]] VoidResult UploadModel(const std::string &path, ModelEntry &entry,
                                       const DecodedModel &decoded) {
    ModelEntry fresh;
    /* Submitted even when a mesh fails, because the ones before it may have moved the shared
       buffers of the scene with this encoder. */
    std::optional<Error> failed;
    auto uploaded = Upload([&](rhi::CommandEncoder &encoder) -> VoidResult {
      for (size_t i = 0u; i < decoded.parts.size(); ++i) {
        const assets::LoadedMesh &part = decoded.parts[i];
        auto mesh = scene.UploadMeshDeviceLocal(device, uploader, encoder, part);
        if (!mesh) {
          failed = std::move(mesh).error();
          break;
        }
        fresh.parts.push_back(*mesh);
        if (auto set = scene.SetMeshLods(*mesh, decoded.part_lods[i]); !set) {
          failed = std::move(set).error();
          break;
        }
        uploaded_bytes +=
            part.vertices.size() * sizeof(assets::MeshVertex) + part.indices.size() * sizeof(u32);
      }
      return {};
    });
    if (uploaded && failed) {
      uploaded = std::unexpected(std::move(*failed));
    }
    if (uploaded) {
      uploaded = UploadMaterials(fresh, decoded);
    }
    if (!uploaded) {
      Release(fresh);
      return uploaded;
    }
    fresh.part_materials = decoded.part_materials;
    /* Entities that are drawn with the version before hold its handles. */
    visit_all = visit_all || entry.Loaded();
    Release(entry);
    entry.parts = std::move(fresh.parts);
    entry.part_materials = std::move(fresh.part_materials);
    entry.materials = std::move(fresh.materials);
    entry.textures = std::move(fresh.textures);
    for (u32 i = 0u; i < entry.parts.size(); ++i) {
      Own({.handle = entry.parts[i], .path = &path, .model = &entry, .submesh = i});
    }
    return {};
  }

  void Own(const MeshOwner &owner) {
    if (mesh_owners.size() <= owner.handle.index) {
      mesh_owners.resize(owner.handle.index + 1u);
    }
    mesh_owners[owner.handle.index] = owner;
  }

  void Release(MeshHandle mesh) {
    if (mesh.index < mesh_owners.size() && mesh_owners[mesh.index].handle == mesh) {
      mesh_owners[mesh.index] = {};
    }
    (void)scene.DestroyMesh(device, mesh);
  }

  /* Uploads the RuntimeMeshes that entities have and the GPU has not, all with one submission. What
     is over the limit of this Update waits for the next. */
  [[nodiscard]] VoidResult UploadRuntime(const ecs::World &world) {
    std::vector<RuntimeEntry *> fresh;
    for (auto [entity, component, geometry] :
         world.View<const ecs::MeshAssetComponent, const ecs::RuntimeMeshComponent>()) {
      const std::shared_ptr<const assets::LoadedMesh> &source = geometry.mesh.data_;
      if (!source || runtime.contains(source.get())) {
        continue;
      }
      const bool empty = source->vertices.empty() || source->indices.empty();
      if (!empty && uploaded_bytes >= config.upload_bytes_per_update) {
        continue;
      }
      RuntimeEntry &entry = runtime[source.get()];
      entry.source = source;
      if (empty) {
        continue;
      }
      if (const char *error = GeometryError(*source)) {
        MOSAIC_LOG_ERROR(logcat::LogRender3D, "A runtime mesh is not drawn: {}", error);
        continue;
      }
      uploaded_bytes += source->vertices.size() * sizeof(assets::MeshVertex) +
                        source->indices.size() * sizeof(u32);
      fresh.push_back(&entry);
    }
    if (fresh.empty()) {
      return {};
    }
    /* As in UploadModel, one that fails must not keep the others from being submitted. */
    VoidResult uploaded = Upload([&](rhi::CommandEncoder &encoder) -> VoidResult {
      for (RuntimeEntry *entry : fresh) {
        auto mesh = scene.UploadMeshDeviceLocal(device, uploader, encoder, *entry->source);
        if (!mesh) {
          MOSAIC_LOG_ERROR(logcat::LogRender3D, "A runtime mesh is not drawn: {}",
                           mesh.error().message);
          continue;
        }
        entry->mesh = *mesh;
        Own({.handle = *mesh, .runtime = entry});
      }
      return {};
    });
    if (!uploaded) {
      /* Nothing arrived, so the next Update tries again. */
      for (RuntimeEntry *entry : fresh) {
        if (entry->mesh.IsValid()) {
          Release(entry->mesh);
        }
        runtime.erase(entry->source.get());
      }
    }
    return uploaded;
  }

  [[nodiscard]] VoidResult UploadMaterials(ModelEntry &fresh, const DecodedModel &decoded) {
    return Upload([&](rhi::CommandEncoder &encoder) -> VoidResult {
      const auto slot = [&](const std::optional<assets::DecodedTexture> &texture) -> Result<u32> {
        if (!texture) {
          return 0u;
        }
        MOSAIC_TRY_ASSIGN(const gfx::GpuTexture2D gpu,
                          gfx::UploadDecodedTexture2D(device, uploader, encoder, *texture));
        fresh.textures.push_back(gpu);
        uploaded_bytes += ByteSize(*texture);
        return gpu.bindless_slot;
      };
      for (const DecodedMaterial &material : decoded.materials) {
        GpuMaterial values = material.values;
        MOSAIC_TRY_ASSIGN(values.albedo_bindless, slot(material.albedo));
        MOSAIC_TRY_ASSIGN(values.normal_bindless, slot(material.normal));
        MOSAIC_TRY_ASSIGN(values.orm_bindless, slot(material.orm));
        values.sampler_bindless = sampler_slot;
        MOSAIC_TRY_ASSIGN(const MaterialHandle handle, scene.CreateMaterial(values));
        fresh.materials.push_back(handle);
      }
      return {};
    });
  }

  void Release(ModelEntry &entry) {
    for (const MeshHandle mesh : entry.parts) {
      Release(mesh);
    }
    for (const MaterialHandle material : entry.materials) {
      (void)scene.DestroyMaterial(material);
    }
    for (gfx::GpuTexture2D &texture : entry.textures) {
      gfx::DestroyTexture2D(device, texture);
    }
    entry.parts.clear();
    entry.part_materials.clear();
    entry.materials.clear();
    entry.textures.clear();
  }

  /* Slot of a texture, 0 until it has been loaded. */
  [[nodiscard]] u32 TextureSlot(TextureKey key) {
    if (key.path.empty()) {
      return 0u;
    }
    const auto [it, added] = textures.try_emplace(std::move(key));
    if (added) {
      RequestTexture(it->first, it->second);
    }
    return it->second.texture.bindless_slot;
  }

  void ApplyMaterial(MaterialEntry &entry) {
    const MaterialAsset &asset = entry.asset;
    const std::array<TextureKey, 5> keys = TextureKeys(asset);
    const GpuMaterial values{
        .base_color = asset.base_color,
        .metallic = asset.metallic,
        .roughness = asset.roughness,
        .albedo_bindless = TextureSlot(keys[0]),
        .normal_bindless = TextureSlot(keys[1]),
        .emissive_strength = asset.emissive_strength,
        .receive_shadows = asset.receive_shadows,
        .apply_fog = asset.apply_fog,
        .orm_bindless = TextureSlot(keys[2]),
        .sampler_bindless = sampler_slot,
        .normal_scale = asset.normal_scale,
        .uv_scale = asset.uv_scale,
        .blend_mode = asset.blend_mode,
        .alpha_cutoff = asset.alpha_cutoff,
        .double_sided = asset.double_sided,
        .emissive_color = asset.emissive_color,
        .emissive_bindless = TextureSlot(keys[3]),
        .height_bindless = TextureSlot(keys[4]),
        .displacement_scale = asset.displacement_scale,
        .tessellation_factor = asset.tessellation_factor,
        .parallax_scale = asset.parallax_scale,
    };
    (void)scene.UpdateMaterial(entry.handle, values);
  }

  /* The entry of a material file; until it is loaded it draws with default values. */
  [[nodiscard]] Result<MaterialEntry *> FindOrAddMaterial(std::string_view path, bool load) {
    if (const auto it = materials.find(path); it != materials.end()) {
      return &it->second;
    }
    MOSAIC_TRY_ASSIGN(const MaterialHandle handle,
                      scene.CreateMaterial({.sampler_bindless = sampler_slot}));
    const auto it = materials.try_emplace(std::string(path)).first;
    it->second.handle = handle;
    it->second.path = &it->first;
    if (material_owners.size() <= handle.index) {
      material_owners.resize(handle.index + 1u);
    }
    material_owners[handle.index] = &it->second;
    if (load) {
      RequestMaterial(it->first, it->second);
    }
    return &it->second;
  }

  /* For a RuntimeMesh of an entity that names no material. */
  [[nodiscard]] Result<MaterialHandle> DefaultMaterial() {
    if (!default_material.IsValid()) {
      MOSAIC_TRY_ASSIGN(default_material, scene.CreateMaterial({.sampler_bindless = sampler_slot}));
    }
    return default_material;
  }

  /* The entries of these paths, found without a lookup by name if an entity is drawn with them. */
  [[nodiscard]] ModelEntry *FindModel(std::string_view path, MeshHandle bound) {
    if (const MeshOwner *owner = OwnerOf(bound);
        owner != nullptr && owner->model != nullptr && *owner->path == path) {
      return owner->model;
    }
    const auto it = models.find(path);
    return it != models.end() ? &it->second : nullptr;
  }

  [[nodiscard]] MaterialEntry *FindMaterial(std::string_view path, MaterialHandle bound) {
    if (bound.index < material_owners.size() && material_owners[bound.index] != nullptr &&
        material_owners[bound.index]->handle == bound &&
        *material_owners[bound.index]->path == path) {
      return material_owners[bound.index];
    }
    const auto it = materials.find(path);
    return it != materials.end() ? &it->second : nullptr;
  }

  [[nodiscard]] const MeshOwner *OwnerOf(MeshHandle mesh) const noexcept {
    if (mesh.index >= mesh_owners.size() || mesh_owners[mesh.index].handle != mesh ||
        !mesh.IsValid()) {
      return nullptr;
    }
    return &mesh_owners[mesh.index];
  }

  /* What an entity is drawn with now. Loading is told apart from a failure by `pending`. */
  [[nodiscard]] Result<std::optional<Binding>> Resolve(const ecs::MeshAssetComponent &component,
                                                       const ecs::RuntimeMeshComponent *geometry,
                                                       MeshHandle bound, bool &pending) {
    if (geometry != nullptr) {
      return ResolveRuntime(component, *geometry, pending);
    }
    const std::string &path = component.mesh.path;
    const ModelEntry *model = nullptr;
    const MeshOwner *owner = OwnerOf(bound);
    if (owner != nullptr && owner->model != nullptr && owner->submesh == component.submesh &&
        *owner->path == path) {
      model = owner->model;
    } else if (!path.empty()) {
      const auto [it, added] = models.try_emplace(path);
      if (added) {
        RequestModel(it->first, it->second);
      }
      model = &it->second;
    }
    if (model == nullptr) {
      return std::nullopt;
    }
    if (!model->Loaded()) {
      pending = model->state.request != assets::kInvalidAsyncRequest;
      return std::nullopt;
    }
    if (component.submesh >= model->parts.size()) {
      if (reported.insert(path + '#' + std::to_string(component.submesh)).second) {
        MOSAIC_LOG_ERROR(logcat::LogRender3D, "'{}' has no submesh {}, it has {}", path,
                         component.submesh, model->parts.size());
      }
      return std::nullopt;
    }
    Binding binding{.mesh = model->parts[component.submesh],
                    .material = model->materials[model->part_materials[component.submesh]]};
    if (!component.material.path.empty()) {
      MOSAIC_TRY_ASSIGN(const MaterialEntry *material,
                        FindOrAddMaterial(component.material.path, true));
      binding.material = material->handle;
    }
    return binding;
  }

  [[nodiscard]] Result<std::optional<Binding>>
  ResolveRuntime(const ecs::MeshAssetComponent &component,
                 const ecs::RuntimeMeshComponent &geometry, bool &pending) {
    if (!geometry.mesh.data_) {
      return std::nullopt;
    }
    const auto it = runtime.find(geometry.mesh.data_.get());
    if (it == runtime.end()) {
      pending = true;
      return std::nullopt;
    }
    it->second.used = update_count;
    if (!it->second.mesh.IsValid()) {
      return std::nullopt;
    }
    Binding binding{.mesh = it->second.mesh};
    if (component.material.path.empty()) {
      MOSAIC_TRY_ASSIGN(binding.material, DefaultMaterial());
    } else {
      MOSAIC_TRY_ASSIGN(const MaterialEntry *material,
                        FindOrAddMaterial(component.material.path, true));
      binding.material = material->handle;
    }
    return binding;
  }

  [[nodiscard]] VoidResult Bind(ecs::World &world) {
    ++update_count;
    MOSAIC_TRY(UploadRuntime(world));
    std::vector<std::pair<ecs::Entity, ecs::RenderMeshRefComponent>> changed;
    std::vector<ecs::Entity> removed;
    const std::vector<ecs::Entity> watched_before = std::exchange(watched, {});
    const auto visit = [&](ecs::Entity entity,
                           const ecs::MeshAssetComponent &component) -> VoidResult {
      const auto *current = world.TryGetConst<ecs::RenderMeshRefComponent>(entity);
      bool pending = false;
      MOSAIC_TRY_ASSIGN(const std::optional<Binding> binding,
                        Resolve(component, world.TryGetConst<ecs::RuntimeMeshComponent>(entity),
                                current != nullptr ? current->mesh : MeshHandle{}, pending));
      if (!binding) {
        /* While another mesh loads, the previous one stays in place. */
        if (current != nullptr && !pending) {
          removed.push_back(entity);
        } else if (current != nullptr) {
          watched.push_back(entity);
          if (const MeshOwner *owner = OwnerOf(current->mesh);
              owner != nullptr && owner->runtime != nullptr) {
            owner->runtime->used = update_count;
          }
        }
        return {};
      }
      if (OwnerOf(binding->mesh)->runtime != nullptr) {
        watched.push_back(entity);
      }
      const ecs::RenderMeshRefComponent wanted{.mesh = binding->mesh,
                                               .material = binding->material,
                                               .visible = component.visible,
                                               .casts_shadow = component.casts_shadow,
                                               .layer_mask = component.layer_mask};
      if (current == nullptr || current->mesh != wanted.mesh ||
          current->material != wanted.material || current->visible != wanted.visible ||
          current->casts_shadow != wanted.casts_shadow ||
          current->layer_mask != wanted.layer_mask) {
        changed.emplace_back(entity, wanted);
      }
      return {};
    };

    using Asset = ecs::MeshAssetComponent;
    using Drawn = ecs::RenderMeshRefComponent;
    using Runtime = ecs::RuntimeMeshComponent;
    const ecs::World &view = world;
    /* After an error on the way, the next Update starts over. */
    if (std::exchange(visit_all, true) || seen_world != world.InstanceId()) {
      for (auto [entity, component] : view.View<const Asset>()) {
        MOSAIC_TRY(visit(entity, component));
      }
    } else {
      /* Only what may have to change: entities that are not drawn yet, those with components that
         were written to, and those with geometry made at run time, whose use is counted. */
      const u32 since = ecs::ClampChangeTick(seen_tick, world.CurrentTick());
      for (auto [entity, component] : view.View<const Asset, ecs::Without<Drawn>>()) {
        MOSAIC_TRY(visit(entity, component));
      }
      for (auto [entity, component] :
           view.View<const Asset, ecs::With<Drawn>, ecs::Changed<Asset>>(since)) {
        MOSAIC_TRY(visit(entity, component));
      }
      for (auto [entity, component] :
           view.View<const Asset, ecs::With<Drawn>, ecs::Changed<Drawn>>(since)) {
        MOSAIC_TRY(visit(entity, component));
      }
      for (auto [entity, component] :
           view.View<const Asset, ecs::With<Drawn>, ecs::With<Runtime>>()) {
        MOSAIC_TRY(visit(entity, component));
      }
      /* Those that waited for another mesh, or have lost their RuntimeMeshComponent, and were not
         visited above. */
      for (const ecs::Entity entity : watched_before) {
        const Asset *component = world.IsValid(entity) ? world.TryGetConst<Asset>(entity) : nullptr;
        if (component != nullptr && world.Has<Drawn>(entity) && !world.Has<Runtime>(entity) &&
            !world.IsChanged<Asset>(entity, since) && !world.IsChanged<Drawn>(entity, since)) {
          MOSAIC_TRY(visit(entity, *component));
        }
      }
    }
    for (auto [entity, reference] :
         view.View<const ecs::RenderMeshRefComponent, ecs::Without<ecs::MeshAssetComponent>>()) {
      if (OwnerOf(reference.mesh) != nullptr) {
        removed.push_back(entity);
      }
    }
    for (const ecs::Entity entity : removed) {
      world.Remove<ecs::RenderMeshRefComponent>(entity);
    }
    for (const auto &[entity, reference] : changed) {
      if (auto *current = world.TryGet<ecs::RenderMeshRefComponent>(entity)) {
        *current = reference;
      } else {
        world.Add<ecs::RenderMeshRefComponent>(entity, reference);
      }
    }
    std::erase_if(runtime, [this](auto &item) {
      if (item.second.used == update_count) {
        return false;
      }
      if (item.second.mesh.IsValid()) {
        Release(item.second.mesh);
      }
      return true;
    });
    /* What is written from here on is newer than this. */
    seen_tick = world.CurrentTick();
    (void)world.AdvanceTick();
    seen_world = world.InstanceId();
    visit_all = false;
    return {};
  }

  void Clear() {
    /* Waits for running loads, which read `assets`; no callback runs after it. */
    loader.Shutdown();
    for (auto &[path, model] : models) {
      Release(model);
    }
    for (auto &[path, material] : materials) {
      (void)scene.DestroyMaterial(material.handle);
    }
    for (auto &[key, texture] : textures) {
      gfx::DestroyTexture2D(device, texture.texture);
    }
    for (auto &[source, entry] : runtime) {
      if (entry.mesh.IsValid()) {
        Release(entry.mesh);
      }
    }
    if (default_material.IsValid()) {
      (void)scene.DestroyMaterial(default_material);
      default_material = {};
    }
    models.clear();
    materials.clear();
    textures.clear();
    runtime.clear();
    mesh_owners.clear();
    material_owners.clear();
    reported.clear();
    watched.clear();
    visit_all = true;
  }

  rhi::RhiDevice &device;
  GpuScene &scene;
  const Assets &assets;
  MeshAssetsConfig config;
  gfx::StagingUploader uploader{};
  rhi::SamplerHandle sampler{};
  u32 sampler_slot = 0u;
  u64 uploaded_bytes = 0u; /* since the start of this Update */

  base::StringMap<ModelEntry> models{};
  base::StringMap<MaterialEntry> materials{};
  std::unordered_map<TextureKey, TextureEntry, TextureKeyHash> textures{};
  std::unordered_map<const assets::LoadedMesh *, RuntimeEntry> runtime{};
  MaterialHandle default_material{};
  u64 update_count = 0u;
  std::vector<MeshOwner> mesh_owners{};           /* by handle index */
  std::vector<MaterialEntry *> material_owners{}; /* by handle index */
  /* What the next Update has to look at besides what has changed since the last one. */
  std::vector<ecs::Entity> watched{};
  bool visit_all = true;
  u64 seen_world = 0u; /* InstanceId of the world of the last Update */
  u32 seen_tick = 0u;
  u64 unload_count = 0u;
  std::unordered_set<std::string> reported{};
  assets::AsyncAssetLoader loader{};
};

RuntimeMesh::RuntimeMesh(std::vector<assets::MeshVertex> vertices, std::vector<u32> indices) {
  auto mesh = std::make_shared<assets::LoadedMesh>();
  mesh->vertices = std::move(vertices);
  mesh->indices = std::move(indices);
  data_ = std::move(mesh);
}

std::span<const assets::MeshVertex> RuntimeMesh::Vertices() const noexcept {
  return data_ ? std::span<const assets::MeshVertex>(data_->vertices)
               : std::span<const assets::MeshVertex>{};
}

std::span<const u32> RuntimeMesh::Indices() const noexcept {
  return data_ ? std::span<const u32>(data_->indices) : std::span<const u32>{};
}

MeshAssets::MeshAssets(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}
MeshAssets::MeshAssets(MeshAssets &&) noexcept = default;
MeshAssets &MeshAssets::operator=(MeshAssets &&) noexcept = default;
MeshAssets::~MeshAssets() = default;

Result<MeshAssets> MeshAssets::Create(rhi::RhiDevice &device, GpuScene &scene, const Assets &assets,
                                      MeshAssetsConfig config) {
  auto impl = std::make_unique<Impl>(device, scene, assets, config);
  MOSAIC_TRY_ASSIGN(impl->uploader, gfx::StagingUploader::Create(device));
  MOSAIC_TRY_ASSIGN(impl->sampler, gfx::CreateLinearRepeatSampler(device));
  MOSAIC_TRY_ASSIGN(impl->sampler_slot, device.GetBindlessIndex(impl->sampler));
  return MeshAssets(std::move(impl));
}

VoidResult MeshAssets::Update(ecs::World &world) {
  /* Does nothing unless this is the first Update, or the first after Clear. */
  impl_->loader.Initialize(impl_->config.max_concurrent_loads);
  impl_->uploader.Reclaim(impl_->device);
  impl_->uploaded_bytes = 0u;
  while (impl_->uploaded_bytes < impl_->config.upload_bytes_per_update &&
         impl_->loader.PollCompletions(1u) > 0u) {
  }
  return impl_->Bind(world);
}

u32 MeshAssets::PendingCount() const noexcept {
  const auto pending = [](const auto &entry) {
    return entry.second.state.request != assets::kInvalidAsyncRequest;
  };
  return static_cast<u32>(std::ranges::count_if(impl_->models, pending) +
                          std::ranges::count_if(impl_->materials, pending) +
                          std::ranges::count_if(impl_->textures, pending));
}

const Error *MeshAssets::LoadError(std::string_view path) const {
  if (const auto it = impl_->models.find(path);
      it != impl_->models.end() && it->second.state.error) {
    return &*it->second.state.error;
  }
  if (const auto it = impl_->materials.find(path);
      it != impl_->materials.end() && it->second.state.error) {
    return &*it->second.state.error;
  }
  for (const bool srgb : {true, false}) {
    const auto it = impl_->textures.find(TextureKey{std::string(path), srgb});
    if (it != impl_->textures.end() && it->second.state.error) {
      return &*it->second.state.error;
    }
  }
  return nullptr;
}

void MeshAssets::Reload(std::string_view path) {
  if (const auto it = impl_->models.find(path); it != impl_->models.end()) {
    impl_->RequestModel(it->first, it->second);
  }
  if (const auto it = impl_->materials.find(path); it != impl_->materials.end()) {
    impl_->RequestMaterial(it->first, it->second);
  }
  for (const bool srgb : {true, false}) {
    const auto it = impl_->textures.find(TextureKey{std::string(path), srgb});
    if (it != impl_->textures.end()) {
      impl_->RequestTexture(it->first, it->second);
    }
  }
}

VoidResult MeshAssets::SetMaterial(std::string_view path, const MaterialAsset &material) {
  MOSAIC_TRY_ASSIGN(MaterialEntry * entry, impl_->FindOrAddMaterial(path, false));
  impl_->Cancel(entry->state);
  entry->asset = material;
  impl_->ApplyMaterial(*entry);
  return {};
}

void MeshAssets::Unload(const ecs::World &world) {
  const u64 now = ++impl_->unload_count;
  const auto keep = [&](const ecs::MeshAssetComponent &component,
                        const ecs::RenderMeshRefComponent &drawn) {
    if (ModelEntry *model = impl_->FindModel(component.mesh.path, drawn.mesh)) {
      model->named = now;
    }
    if (component.material.path.empty()) {
      return;
    }
    if (MaterialEntry *material = impl_->FindMaterial(component.material.path, drawn.material)) {
      material->named = now;
    }
  };
  for (auto [entity, component, drawn] :
       world.View<const ecs::MeshAssetComponent, const ecs::RenderMeshRefComponent>()) {
    keep(component, drawn);
  }
  for (auto [entity, component] :
       world.View<const ecs::MeshAssetComponent, ecs::Without<ecs::RenderMeshRefComponent>>()) {
    keep(component, {});
  }
  std::erase_if(impl_->models, [&](auto &item) {
    if (item.second.named == now) {
      return false;
    }
    impl_->Cancel(item.second.state);
    impl_->Release(item.second);
    return true;
  });
  std::unordered_set<TextureKey, TextureKeyHash> used;
  std::erase_if(impl_->materials, [&](auto &item) {
    if (item.second.named == now) {
      const auto keys = TextureKeys(item.second.asset);
      used.insert(keys.begin(), keys.end());
      return false;
    }
    impl_->Cancel(item.second.state);
    (void)impl_->scene.DestroyMaterial(item.second.handle);
    impl_->material_owners[item.second.handle.index] = nullptr;
    return true;
  });
  std::erase_if(impl_->textures, [&](auto &item) {
    if (used.contains(item.first)) {
      return false;
    }
    impl_->Cancel(item.second.state);
    gfx::DestroyTexture2D(impl_->device, item.second.texture);
    return true;
  });
}

void MeshAssets::Clear() { impl_->Clear(); }

} // namespace mosaic::gfx_3d
