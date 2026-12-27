#include "modules/editor_assets/mesh_view.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>

#include <glm/common.hpp>
#include <glm/exponential.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <mosaic/gfx_3d/depth_convention.hpp>

namespace mosaic::editor {

namespace {

constexpr u32 kAlbedoSide = 1024u;
constexpr f32 kFovY = 0.61086524f; // 35 degrees, for little distortion

[[nodiscard]] glm::vec3 Position(const assets::MeshVertex &v) noexcept {
  return {v.px, v.py, v.pz};
}

// The tone mapper darkens and compresses; this undoes it, so that the background keeps its color.
[[nodiscard]] glm::vec3 BeforeToneMapping(const glm::vec3 &color) {
  const glm::vec3 linear = glm::pow(color, glm::vec3(2.2f));
  return glm::min(0.85f * linear / (1.0f - glm::min(linear, 0.9f)), glm::vec3(1.0f));
}

// The part of a mesh that one submesh draws, with its own vertices.
[[nodiscard]] assets::LoadedMesh Part(const assets::LoadedMesh &mesh,
                                      const assets::SubMesh &submesh) {
  assets::LoadedMesh part;
  std::unordered_map<u32, u32> remap;
  const size_t end =
      std::min<size_t>(size_t{submesh.first_index} + submesh.index_count, mesh.indices.size());
  for (size_t i = submesh.first_index; i < end; ++i) {
    const u32 index = mesh.indices[i];
    const auto [entry, added] = remap.emplace(index, static_cast<u32>(part.vertices.size()));
    if (added) {
      part.vertices.push_back(mesh.vertices[index]);
    }
    part.indices.push_back(entry->second);
  }
  return part;
}

} // namespace

Result<std::shared_ptr<const MeshData>> LoadMeshData(const Assets &assets, std::string_view path) {
  auto data = std::make_shared<MeshData>();
  MOSAIC_TRY_ASSIGN(data->mesh, assets::LoadMesh(assets, path));
  if (data->mesh.vertices.empty() || data->mesh.indices.empty()) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "the file holds no triangles"});
  }
  glm::vec3 low(std::numeric_limits<f32>::max());
  glm::vec3 high(std::numeric_limits<f32>::lowest());
  for (const assets::MeshVertex &vertex : data->mesh.vertices) {
    low = glm::min(low, Position(vertex));
    high = glm::max(high, Position(vertex));
  }
  data->center = 0.5f * (low + high);
  f32 squared = 0.0f;
  for (const assets::MeshVertex &vertex : data->mesh.vertices) {
    const glm::vec3 offset = Position(vertex) - data->center;
    squared = std::max(squared, glm::dot(offset, offset));
  }
  data->radius = std::max(std::sqrt(squared), 1e-6f);

  if (data->mesh.submeshes.size() > 1u) {
    for (const assets::SubMesh &submesh : data->mesh.submeshes) {
      data->parts.push_back(Part(data->mesh, submesh));
    }
  }

  data->albedo.resize(data->mesh.materials.size());
  for (size_t i = 0u; i < data->mesh.materials.size(); ++i) {
    std::optional<assets::DecodedImage> &image = data->mesh.materials[i].albedo_image;
    if (!image) {
      continue;
    }
    for (assets::MipLevel &level : assets::GenerateMipChainRgba8(*image, true)) {
      if (level.width <= kAlbedoSide && level.height <= kAlbedoSide) {
        data->albedo[i].push_back(
            {.width = level.width, .height = level.height, .data = std::move(level.pixels)});
      }
    }
    image.reset();
  }
  return std::shared_ptr<const MeshData>(std::move(data));
}

MeshModel::~MeshModel() {
  scene_.DestroyAll(device_);
  for (const rhi::TextureHandle texture : textures_) {
    (void)device_.Destroy(texture);
  }
}

MeshStudio::~MeshStudio() {
  if (sampler_) {
    (void)uploads_.Device().Destroy(sampler_.handle);
  }
}

Result<std::unique_ptr<MeshModel>> MeshStudio::Build(const MeshData &data) {
  rhi::RhiDevice &device = uploads_.Device();
  if (!sampler_) {
    MOSAIC_TRY_ASSIGN(sampler_, device.CreateBoundSampler({.filter = rhi::FilterMode::TRILINEAR}));
  }
  std::unique_ptr<MeshModel> model(new MeshModel(device));
  const assets::LoadedMesh &mesh = data.mesh;

  std::vector<u32> albedo(data.albedo.size(), 0u);
  for (size_t i = 0u; i < data.albedo.size(); ++i) {
    if (!data.albedo[i].empty()) {
      MOSAIC_TRY_ASSIGN(const rhi::BoundTexture texture,
                        uploads_.Add(rhi::Format::R8G8B8A8_UNORM_SRGB, data.albedo[i]));
      model->textures_.push_back(texture.handle);
      albedo[i] = texture.sampled_slot;
    }
  }

  const glm::mat4 place =
      glm::translate(glm::scale(glm::mat4(1.0f), glm::vec3(1.0f / data.radius)), -data.center);
  const auto add = [&](const assets::LoadedMesh &part, u32 material) -> VoidResult {
    gfx_3d::GpuMaterial surface;
    surface.double_sided = true;
    if (material < mesh.materials.size()) {
      const assets::ImportedMaterial &from = mesh.materials[material];
      surface.base_color = {from.base_color_factor[0], from.base_color_factor[1],
                            from.base_color_factor[2], from.base_color_factor[3]};
      surface.metallic = from.metallic_factor;
      surface.roughness = from.roughness_factor;
      surface.albedo_bindless = albedo[material];
      surface.sampler_bindless = sampler_.slot;
    }
    MOSAIC_TRY_ASSIGN(const auto handle, model->scene_.UploadMesh(device, part));
    MOSAIC_TRY_ASSIGN(const auto look, model->scene_.CreateMaterial(surface));
    model->scene_.Submit({.model = place, .mesh = handle, .material = look});
    return {};
  };
  if (data.parts.empty()) {
    MOSAIC_TRY(add(mesh, mesh.submeshes.empty() ? 0u : mesh.submeshes.front().material_index));
  } else {
    for (size_t i = 0u; i < data.parts.size(); ++i) {
      if (!data.parts[i].indices.empty()) {
        MOSAIC_TRY(add(data.parts[i], mesh.submeshes[i].material_index));
      }
    }
  }
  return model;
}

Result<const SceneViewShared *> MeshStudio::Shared() {
  if (external_shared_ != nullptr) {
    return external_shared_;
  }
  if (!shared_) {
    MOSAIC_TRY_ASSIGN(shared_, SceneViewShared::Create(uploads_.Device(), content_, reloader_));
  }
  return shared_.get();
}

VoidResult MeshStudio::Render(gfx::FrameBuilder &frame, SceneView &view, gfx::GraphHandle picture,
                              const MeshModel &model, const Orbit &orbit,
                              const glm::vec3 &background) {
  const std::array<u32, 2> extent = frame.Extent(picture);
  const f32 aspect = static_cast<f32>(extent[0]) / static_cast<f32>(extent[1]);
  // The unit sphere fits the narrower of the two directions, with a margin.
  const f32 half = std::atan(std::tan(0.5f * kFovY) * std::min(aspect, 1.0f));
  const f32 distance = 1.08f * orbit.zoom / std::sin(half);
  const glm::vec3 to_eye(std::cos(orbit.pitch) * std::sin(orbit.yaw), std::sin(orbit.pitch),
                         std::cos(orbit.pitch) * std::cos(orbit.yaw));
  const f32 near_z = std::max(distance - 1.5f, 0.02f);
  const f32 far_z = distance + 4.0f;

  SceneViewInput input{};
  input.scene = &model.scene_;
  input.camera.position = distance * to_eye;
  input.camera.view =
      glm::lookAt(input.camera.position, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
  input.camera.proj = gfx_3d::ReverseZPerspective(kFovY, aspect, near_z, far_z);
  input.camera.fovy_rad = kFovY;
  input.camera.near_z = near_z;
  input.camera.far_z = far_z;
  // From above and to the left of the viewer, wherever the camera is.
  const f32 sun_yaw = orbit.yaw - 0.7f;
  input.sun.direction = glm::normalize(glm::vec3(std::sin(sun_yaw), 0.9f, std::cos(sun_yaw)));
  input.sun.intensity = 2.5f;
  input.sky = false;
  input.shadows = false; // one object shades itself too coarsely to look right
  input.background = BeforeToneMapping(background);
  return view.AddToGraph(frame, picture, input);
}

} // namespace mosaic::editor
