#include "mesh_cook.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <map>
#include <system_error>
#include <unordered_map>
#include <utility>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <nlohmann/json.hpp>

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include "file_io.hpp"

namespace mosaic::cook {
namespace {

using Json = nlohmann::json;

constexpr int kUnsignedByte = 5121;
constexpr int kUnsignedShort = 5123;
constexpr int kUnsignedInt = 5125;
constexpr int kFloat = 5126;
constexpr int kArrayBuffer = 34962;
constexpr int kElementArrayBuffer = 34963;
constexpr f32 kTimeEpsilon = 1e-5f;

[[nodiscard]] std::unexpected<Error> Invalid(std::string message) {
  return std::unexpected(Error{ErrorCategory::InvalidArgument, "cook-mesh: " + std::move(message)});
}

/* The BIN chunk with its buffer views and accessors. Elements are copied as stored, so the host
 * must be little-endian. */
struct Buffers {
  std::vector<u8> bin;
  Json views = Json::array();
  Json accessors = Json::array();

  std::size_t View(const void *data, std::size_t size, int target = 0) {
    bin.resize((bin.size() + 3u) / 4u * 4u);
    Json view{{"buffer", 0}, {"byteOffset", bin.size()}, {"byteLength", size}};
    if (target != 0) {
      view["target"] = target;
    }
    const auto *bytes = static_cast<const u8 *>(data);
    bin.insert(bin.end(), bytes, bytes + size);
    views.push_back(std::move(view));
    return views.size() - 1u;
  }

  template <typename T>
  std::size_t Accessor(const std::vector<T> &values, std::size_t per_element, int component,
                       const char *type, int target = 0) {
    Json accessor{{"bufferView", View(values.data(), values.size() * sizeof(T), target)},
                  {"componentType", component},
                  {"count", values.size() / per_element},
                  {"type", type}};
    accessors.push_back(std::move(accessor));
    return accessors.size() - 1u;
  }

  void Bounds(std::size_t accessor, const std::vector<f32> &values, std::size_t width) {
    std::vector<f32> lo(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(width));
    std::vector<f32> hi = lo;
    for (std::size_t i = 0u; i < values.size(); ++i) {
      lo[i % width] = std::min(lo[i % width], values[i]);
      hi[i % width] = std::max(hi[i % width], values[i]);
    }
    accessors[accessor]["min"] = lo;
    accessors[accessor]["max"] = hi;
  }
};

[[nodiscard]] bool AllFinite(const f32 *values, std::size_t count) noexcept {
  return std::all_of(values, values + count, [](f32 v) { return std::isfinite(v); });
}

[[nodiscard]] bool Near(const glm::mat4 &a, const glm::mat4 &b) noexcept {
  for (int c = 0; c < 4; ++c) {
    for (int r = 0; r < 4; ++r) {
      if (std::abs(a[c][r] - b[c][r]) > 1e-4f * (1.0f + std::abs(b[c][r]))) {
        return false;
      }
    }
  }
  return true;
}

/* Animated nodes may not use a matrix, so a bind pose is split into TRS. A degenerate one keeps
 * its matrix. */
void SetTransform(Json &node, const glm::mat4 &m) {
  glm::mat3 basis(m);
  glm::vec3 scale(glm::length(basis[0]), glm::length(basis[1]), glm::length(basis[2]));
  if (glm::determinant(basis) < 0.0f) {
    scale = -scale;
  }
  if (std::min({std::abs(scale.x), std::abs(scale.y), std::abs(scale.z)}) < 1e-12f) {
    node["matrix"] = std::vector<f32>(glm::value_ptr(m), glm::value_ptr(m) + 16);
    return;
  }
  for (int c = 0; c < 3; ++c) {
    basis[c] /= scale[c];
  }
  const glm::quat r = glm::normalize(glm::quat_cast(basis));
  if (glm::vec3(m[3]) != glm::vec3(0.0f)) {
    node["translation"] = {m[3].x, m[3].y, m[3].z};
  }
  if (r != glm::quat(1.0f, 0.0f, 0.0f, 0.0f)) {
    node["rotation"] = {r.x, r.y, r.z, r.w};
  }
  if (scale != glm::vec3(1.0f)) {
    node["scale"] = {scale.x, scale.y, scale.z};
  }
}

/* Joint i becomes node i. */
[[nodiscard]] Result<Json> JointNodes(const assets::SkeletonAsset &skeleton) {
  const u32 count = skeleton.JointCount();
  if (count == 0u || count > 0xFFFFu || skeleton.parent_indices.size() != count ||
      skeleton.inverse_bind_matrices.size() != count || skeleton.local_bind_poses.size() != count) {
    return Invalid("skeleton arrays are empty or differ in length");
  }
  Json nodes = Json::array();
  std::vector<i32> open; /* path from the root to the previous joint */
  for (u32 j = 0u; j < count; ++j) {
    const i32 parent = skeleton.parent_indices[j];
    while (!open.empty() && open.back() != parent) {
      open.pop_back();
    }
    if (j == 0u ? parent != -1 : open.empty()) {
      return Invalid("skeleton needs one root and joints listed depth first");
    }
    open.push_back(static_cast<i32>(j));
    if (!AllFinite(glm::value_ptr(skeleton.local_bind_poses[j]), 16u) ||
        !AllFinite(glm::value_ptr(skeleton.inverse_bind_matrices[j]), 16u)) {
      return Invalid("skeleton matrix is not finite");
    }
    if (skeleton.node_prefix.size() == count && !Near(skeleton.node_prefix[j], glm::mat4(1.0f))) {
      return Invalid("node prefix transforms are not supported");
    }
    Json node{{"name", skeleton.joint_names[j]}};
    SetTransform(node, skeleton.local_bind_poses[j]);
    nodes.push_back(std::move(node));
    if (parent >= 0) {
      nodes[static_cast<std::size_t>(parent)]["children"].push_back(j);
    }
  }
  return nodes;
}

/* glTF has no global_inverse, so the root joint and its keys take it in. */
[[nodiscard]] Result<assets::LoadedMesh> FoldGlobalInverse(const assets::LoadedMesh &mesh) {
  assets::LoadedMesh out = mesh;
  assets::SkeletonAsset &skeleton = *out.skeleton;
  const glm::mat4 fold = std::exchange(skeleton.global_inverse, glm::mat4(1.0f));
  const f32 scale = glm::length(glm::vec3(fold[0]));
  if (!AllFinite(glm::value_ptr(fold), 16u) || scale < 1e-12f ||
      skeleton.local_bind_poses.empty()) {
    return Invalid("global_inverse cannot be applied to the root joint");
  }
  skeleton.local_bind_poses.front() = fold * skeleton.local_bind_poses.front();
  const glm::mat3 turn = glm::mat3(fold) / scale;
  const bool is_similarity = Near(glm::mat4(glm::transpose(turn) * turn), glm::mat4(1.0f)) &&
                             glm::determinant(turn) > 0.0f;
  for (assets::AnimationClip &clip : out.clips) {
    for (assets::JointTrack &track : clip.tracks) {
      if (track.joint_index != 0u) {
        continue;
      }
      if (!is_similarity) {
        return Invalid("clip '" + clip.name + "' animates a root with a skewed global_inverse");
      }
      for (glm::vec3 &position : track.positions) {
        position = glm::vec3(fold * glm::vec4(position, 1.0f));
      }
      for (glm::quat &rotation : track.rotations) {
        rotation = glm::normalize(glm::quat_cast(turn) * rotation);
      }
      for (glm::vec3 &size : track.scales) {
        size *= scale;
      }
    }
  }
  return out;
}

struct Channel {
  u32 joint = 0u;
  const char *path = "";
  std::size_t width = 0u;
  std::vector<f32> times;
  std::vector<f32> values;
};

/* Keys inside [0, duration] with strictly ascending times; a key past the end becomes the
 * interpolated value at the end. */
void TrimKeys(Channel &channel, f32 duration) {
  const std::size_t width = channel.width;
  std::size_t first = 0u;
  while (first + 1u < channel.times.size() && channel.times[first + 1u] <= 0.0f) {
    ++first;
  }
  std::vector<f32> times;
  std::vector<f32> values;
  for (std::size_t i = first; i < channel.times.size(); ++i) {
    const f32 time = std::max(channel.times[i], 0.0f);
    if (!times.empty() && time <= times.back()) {
      continue;
    }
    const f32 *key = channel.values.data() + i * width;
    if (!times.empty() && time > duration + kTimeEpsilon) {
      if (times.back() < duration - kTimeEpsilon) {
        const f32 *previous = values.data() + values.size() - width;
        const f32 alpha = (duration - times.back()) / (time - times.back());
        f32 dot = 0.0f;
        for (std::size_t c = 0u; c < width; ++c) {
          dot += previous[c] * key[c];
        }
        const f32 sign = width == 4u && dot < 0.0f ? -1.0f : 1.0f;
        std::array<f32, 4> mixed{};
        f32 length = 0.0f;
        for (std::size_t c = 0u; c < width; ++c) {
          mixed[c] = previous[c] + (key[c] * sign - previous[c]) * alpha;
          length += mixed[c] * mixed[c];
        }
        const f32 norm = width == 4u && length > 0.0f ? 1.0f / std::sqrt(length) : 1.0f;
        times.push_back(duration);
        for (std::size_t c = 0u; c < width; ++c) {
          values.push_back(mixed[c] * norm);
        }
      }
      break;
    }
    times.push_back(time);
    values.insert(values.end(), key, key + width);
  }
  channel.times = std::move(times);
  channel.values = std::move(values);
}

[[nodiscard]] Result<std::vector<Channel>> ClipChannels(const assets::AnimationClip &clip,
                                                        u32 joint_count) {
  std::vector<Channel> channels;
  std::map<std::pair<u32, std::string_view>, std::size_t> index;
  /* A later track of the same joint and property replaces the earlier one. */
  const auto add = [&](Channel channel) {
    const auto [it, inserted] = index.try_emplace({channel.joint, channel.path}, channels.size());
    if (inserted) {
      channels.push_back(std::move(channel));
    } else {
      channels[it->second] = std::move(channel);
    }
  };
  for (const assets::JointTrack &track : clip.tracks) {
    if (track.joint_index >= joint_count || track.pos_times.size() != track.positions.size() ||
        track.rot_times.size() != track.rotations.size() ||
        track.scl_times.size() != track.scales.size()) {
      return Invalid("clip '" + clip.name + "' has an invalid track");
    }
    const auto vectors = [&](const char *path, const std::vector<f32> &times,
                             const std::vector<glm::vec3> &source) {
      if (times.empty()) {
        return;
      }
      Channel channel{track.joint_index, path, 3u, times, {}};
      for (const glm::vec3 &v : source) {
        channel.values.insert(channel.values.end(), {v.x, v.y, v.z});
      }
      add(std::move(channel));
    };
    vectors("translation", track.pos_times, track.positions);
    if (!track.rot_times.empty()) {
      Channel channel{track.joint_index, "rotation", 4u, track.rot_times, {}};
      for (const glm::quat &q : track.rotations) {
        channel.values.insert(channel.values.end(), {q.x, q.y, q.z, q.w});
      }
      add(std::move(channel));
    }
    vectors("scale", track.scl_times, track.scales);
  }
  f32 end = 0.0f;
  for (Channel &channel : channels) {
    if (!AllFinite(channel.times.data(), channel.times.size()) ||
        !AllFinite(channel.values.data(), channel.values.size())) {
      return Invalid("clip '" + clip.name + "' has a non-finite key");
    }
    TrimKeys(channel, clip.duration);
    end = std::max(end, channel.times.back());
  }
  /* glTF has no clip length: it is the last key time. */
  if (!channels.empty() && end < clip.duration - kTimeEpsilon) {
    Channel &channel = channels.front();
    const std::vector<f32> last(channel.values.end() - static_cast<std::ptrdiff_t>(channel.width),
                                channel.values.end());
    channel.times.push_back(clip.duration);
    channel.values.insert(channel.values.end(), last.begin(), last.end());
  }
  return channels;
}

[[nodiscard]] Result<Json> Animations(const assets::LoadedMesh &mesh, Buffers &buffers) {
  Json animations = Json::array();
  std::map<std::vector<f32>, std::size_t> inputs; /* key times shared between channels */
  for (const assets::AnimationClip &clip : mesh.clips) {
    MOSAIC_TRY_ASSIGN(const std::vector<Channel> channels,
                      ClipChannels(clip, mesh.skeleton->JointCount()));
    if (channels.empty()) {
      continue;
    }
    Json samplers = Json::array();
    Json targets = Json::array();
    for (const Channel &channel : channels) {
      auto input = inputs.find(channel.times);
      if (input == inputs.end()) {
        const std::size_t accessor = buffers.Accessor(channel.times, 1u, kFloat, "SCALAR");
        buffers.Bounds(accessor, channel.times, 1u);
        input = inputs.emplace(channel.times, accessor).first;
      }
      const std::size_t output = buffers.Accessor(channel.values, channel.width, kFloat,
                                                  channel.width == 4u ? "VEC4" : "VEC3");
      targets.push_back({{"sampler", samplers.size()},
                         {"target", {{"node", channel.joint}, {"path", channel.path}}}});
      samplers.push_back({{"input", input->second}, {"output", output}});
    }
    animations.push_back(
        {{"name", clip.name}, {"channels", std::move(targets)}, {"samplers", std::move(samplers)}});
  }
  return animations;
}

void AppendBytes(void *context, void *data, int size) {
  auto *out = static_cast<std::vector<u8> *>(context);
  const auto *bytes = static_cast<const u8 *>(data);
  out->insert(out->end(), bytes, bytes + size);
}

/* Materials with their textures embedded as PNG; identical images are stored once. */
[[nodiscard]] VoidResult WriteMaterials(const assets::LoadedMesh &mesh, Buffers &buffers,
                                        Json &root) {
  std::map<std::vector<u8>, std::size_t> pngs;
  const auto texture =
      [&](const std::optional<assets::DecodedImage> &image) -> Result<std::optional<Json>> {
    if (!image) {
      return std::optional<Json>{};
    }
    if (image->width == 0u || image->height == 0u || image->width > assets::kMaxImageDimension ||
        image->height > assets::kMaxImageDimension ||
        image->pixels.size() != std::size_t{image->width} * image->height * 4u) {
      return Invalid("texture is not tightly packed RGBA8");
    }
    std::vector<u8> png;
    if (stbi_write_png_to_func(AppendBytes, &png, static_cast<int>(image->width),
                               static_cast<int>(image->height), 4, image->pixels.data(),
                               static_cast<int>(image->width * 4u)) == 0) {
      return Invalid("PNG encoding failed");
    }
    auto found = pngs.find(png);
    if (found == pngs.end()) {
      const std::size_t view = buffers.View(png.data(), png.size());
      root["images"].push_back({{"bufferView", view}, {"mimeType", "image/png"}});
      root["textures"].push_back({{"source", root["images"].size() - 1u}});
      found = pngs.emplace(std::move(png), root["textures"].size() - 1u).first;
    }
    return std::optional<Json>(Json{{"index", found->second}});
  };

  for (const assets::ImportedMaterial &source : mesh.materials) {
    const auto unit = [](f32 v) { return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f; };
    const auto &base = source.base_color_factor;
    Json pbr{{"baseColorFactor", {unit(base[0]), unit(base[1]), unit(base[2]), unit(base[3])}},
             {"metallicFactor", unit(source.metallic_factor)},
             {"roughnessFactor", unit(source.roughness_factor)}};
    Json material{{"name", source.name},
                  {"emissiveFactor",
                   {unit(source.emissive_factor[0]), unit(source.emissive_factor[1]),
                    unit(source.emissive_factor[2])}}};
    MOSAIC_TRY_ASSIGN(const auto albedo, texture(source.albedo_image));
    MOSAIC_TRY_ASSIGN(const auto normal, texture(source.normal_image));
    MOSAIC_TRY_ASSIGN(const auto orm, texture(source.orm_image));
    if (albedo) {
      pbr["baseColorTexture"] = *albedo;
    }
    if (orm) {
      pbr["metallicRoughnessTexture"] = *orm;
    }
    if (normal) {
      material["normalTexture"] = *normal;
    }
    material["pbrMetallicRoughness"] = std::move(pbr);
    root["materials"].push_back(std::move(material));
  }
  return {};
}

/* One glTF mesh per submesh, holding the vertices it references in order of first use. */
[[nodiscard]] VoidResult WriteSubmesh(const assets::LoadedMesh &mesh, const assets::SubMesh &sub,
                                      Buffers &buffers, Json &root) {
  if (sub.index_count == 0u || sub.index_count % 3u != 0u ||
      sub.first_index > mesh.indices.size() ||
      sub.index_count > mesh.indices.size() - sub.first_index) {
    return Invalid("submesh '" + sub.name + "' has an invalid index range");
  }
  std::unordered_map<u32, u32> remap;
  std::vector<u32> source;
  std::vector<u32> indices;
  for (u32 i = 0u; i < sub.index_count; ++i) {
    const u32 vertex = mesh.indices[sub.first_index + i];
    if (vertex >= mesh.vertices.size()) {
      return Invalid("vertex index is out of range");
    }
    const auto [it, inserted] = remap.try_emplace(vertex, static_cast<u32>(source.size()));
    if (inserted) {
      source.push_back(vertex);
    }
    indices.push_back(it->second);
  }

  std::vector<f32> positions;
  std::vector<f32> normals;
  std::vector<f32> uvs;
  std::vector<f32> tangents;
  bool any_uv = false;
  bool any_tangent = false;
  for (const u32 i : source) {
    const assets::MeshVertex &v = mesh.vertices[i];
    const std::array<f32, 12> all{v.px, v.py, v.pz, v.nx, v.ny, v.nz,
                                  v.u,  v.v,  v.tx, v.ty, v.tz, v.tw};
    if (!AllFinite(all.data(), all.size())) {
      return Invalid("vertex is not finite");
    }
    positions.insert(positions.end(), {v.px, v.py, v.pz});
    /* glTF requires unit normals and tangents. */
    const glm::vec3 n(v.nx, v.ny, v.nz);
    const glm::vec3 unit_n = glm::length(n) > 1e-6f ? glm::normalize(n) : glm::vec3(0, 1, 0);
    normals.insert(normals.end(), {unit_n.x, unit_n.y, unit_n.z});
    uvs.insert(uvs.end(), {v.u, v.v});
    any_uv = any_uv || v.u != 0.0f || v.v != 0.0f;
    const glm::vec3 t(v.tx, v.ty, v.tz);
    const bool has_t = glm::length(t) > 1e-6f;
    const glm::vec3 unit_t = has_t ? glm::normalize(t) : glm::vec3(1, 0, 0);
    tangents.insert(tangents.end(), {unit_t.x, unit_t.y, unit_t.z, v.tw < 0.0f ? -1.0f : 1.0f});
    any_tangent = any_tangent || has_t;
  }

  Json attributes;
  const std::size_t position = buffers.Accessor(positions, 3u, kFloat, "VEC3", kArrayBuffer);
  buffers.Bounds(position, positions, 3u);
  attributes["POSITION"] = position;
  attributes["NORMAL"] = buffers.Accessor(normals, 3u, kFloat, "VEC3", kArrayBuffer);
  if (any_uv) {
    attributes["TEXCOORD_0"] = buffers.Accessor(uvs, 2u, kFloat, "VEC2", kArrayBuffer);
  }
  if (any_tangent) {
    attributes["TANGENT"] = buffers.Accessor(tangents, 4u, kFloat, "VEC4", kArrayBuffer);
  }

  if (mesh.skeleton) {
    std::vector<u16> joints;
    std::vector<u8> weights;
    for (const u32 i : source) {
      assets::MeshSkinWeight skin{};
      if (!mesh.skin_weights.empty()) {
        skin = mesh.skin_weights[i];
      }
      if (skin.weights[0] + skin.weights[1] + skin.weights[2] + skin.weights[3] == 0) {
        skin = {{0, 0, 0, 0}, {255, 0, 0, 0}};
      }
      for (std::size_t c = 0u; c < 4u; ++c) {
        const u16 joint = skin.weights[c] == 0u ? u16{0} : skin.joints[c];
        if (joint >= mesh.skeleton->JointCount()) {
          return Invalid("skin weight references a missing joint");
        }
        joints.push_back(joint);
        weights.push_back(skin.weights[c]);
      }
    }
    attributes["JOINTS_0"] = buffers.Accessor(joints, 4u, kUnsignedShort, "VEC4", kArrayBuffer);
    const std::size_t weight = buffers.Accessor(weights, 4u, kUnsignedByte, "VEC4", kArrayBuffer);
    buffers.accessors[weight]["normalized"] = true;
    attributes["WEIGHTS_0"] = weight;
  }

  Json primitive{
      {"attributes", std::move(attributes)},
      {"indices", buffers.Accessor(indices, 1u, kUnsignedInt, "SCALAR", kElementArrayBuffer)}};
  if (!mesh.materials.empty()) {
    if (sub.material_index >= mesh.materials.size()) {
      return Invalid("submesh '" + sub.name + "' references a missing material");
    }
    primitive["material"] = sub.material_index;
  }
  root["meshes"].push_back(
      {{"name", sub.name}, {"primitives", Json::array({std::move(primitive)})}});
  return {};
}

[[nodiscard]] std::vector<u8> AssembleGlb(const Json &root, std::vector<u8> bin) {
  std::string json = root.dump(-1, ' ', false, Json::error_handler_t::replace);
  json.resize((json.size() + 3u) / 4u * 4u, ' ');
  bin.resize((bin.size() + 3u) / 4u * 4u);

  std::vector<u8> out;
  const auto word = [&](std::size_t value) {
    for (u32 shift = 0u; shift < 32u; shift += 8u) {
      out.push_back(static_cast<u8>(static_cast<u32>(value) >> shift));
    }
  };
  word(0x46546C67u); /* "glTF" */
  word(2u);
  word(12u + 8u + json.size() + (bin.empty() ? 0u : 8u + bin.size()));
  word(json.size());
  word(0x4E4F534Au); /* "JSON" */
  out.insert(out.end(), json.begin(), json.end());
  if (!bin.empty()) {
    word(bin.size());
    word(0x004E4942u); /* "BIN" */
    out.insert(out.end(), bin.begin(), bin.end());
  }
  return out;
}

#if defined(MOSAIC_COOK_HAS_IMPORTERS)
[[nodiscard]] std::string Utf8(const std::filesystem::path &path) {
  const std::u8string text = path.u8string();
  return std::string(text.begin(), text.end());
}
#endif

} /* namespace */

Result<std::vector<u8>> EncodeGlb(const assets::LoadedMesh &mesh) {
  if (mesh.skeleton && !Near(mesh.skeleton->global_inverse, glm::mat4(1.0f))) {
    MOSAIC_TRY_ASSIGN(const assets::LoadedMesh folded, FoldGlobalInverse(mesh));
    return EncodeGlb(folded);
  }
  if (mesh.vertices.empty() && (!mesh.skeleton || mesh.clips.empty())) {
    return Invalid("nothing to write: no geometry and no animation");
  }
  if (!mesh.skeleton && !mesh.clips.empty()) {
    return Invalid("animation clips need a skeleton");
  }
  if (!mesh.skin_weights.empty() && mesh.skin_weights.size() != mesh.vertices.size()) {
    return Invalid("skin weights are not parallel to the vertices");
  }

  Buffers buffers;
  Json root{{"asset", {{"version", "2.0"}, {"generator", "mosaic-cook"}}}};
  Json nodes = Json::array();
  Json scene_nodes = Json::array();
  if (mesh.skeleton) {
    MOSAIC_TRY_ASSIGN(nodes, JointNodes(*mesh.skeleton));
    scene_nodes.push_back(0);
  }

  if (!mesh.vertices.empty()) {
    if (mesh.submeshes.empty()) {
      return Invalid("mesh has no submeshes");
    }
    MOSAIC_TRY(WriteMaterials(mesh, buffers, root));
    for (std::size_t s = 0u; s < mesh.submeshes.size(); ++s) {
      MOSAIC_TRY(WriteSubmesh(mesh, mesh.submeshes[s], buffers, root));
      Json node{{"name", mesh.submeshes[s].name}, {"mesh", s}};
      if (mesh.skeleton) {
        /* A second scene root would add a joint, so skinned meshes hang under the root joint. */
        node["skin"] = 0;
        nodes[0]["children"].push_back(nodes.size());
      } else {
        scene_nodes.push_back(nodes.size());
      }
      nodes.push_back(std::move(node));
    }
    if (mesh.skeleton) {
      std::vector<f32> matrices;
      Json joints = Json::array();
      for (u32 j = 0u; j < mesh.skeleton->JointCount(); ++j) {
        const f32 *m = glm::value_ptr(mesh.skeleton->inverse_bind_matrices[j]);
        matrices.insert(matrices.end(), m, m + 16);
        joints.push_back(j);
      }
      root["skins"] =
          Json::array({{{"joints", std::move(joints)},
                        {"inverseBindMatrices", buffers.Accessor(matrices, 16u, kFloat, "MAT4")}}});
    }
  }

  if (!mesh.clips.empty()) {
    MOSAIC_TRY_ASSIGN(Json animations, Animations(mesh, buffers));
    if (!animations.empty()) {
      root["animations"] = std::move(animations);
    }
  }

  root["scene"] = 0;
  root["scenes"] = Json::array({{{"nodes", std::move(scene_nodes)}}});
  root["nodes"] = std::move(nodes);
  if (!buffers.bin.empty()) {
    root["buffers"] = Json::array({{{"byteLength", (buffers.bin.size() + 3u) / 4u * 4u}}});
    root["bufferViews"] = std::move(buffers.views);
    root["accessors"] = std::move(buffers.accessors);
  }
  return AssembleGlb(root, std::move(buffers.bin));
}

Result<std::string> RunCookMesh(std::span<const std::string_view> args) {
#if !defined(MOSAIC_COOK_HAS_IMPORTERS)
  (void)args;
  return std::unexpected(
      Error{ErrorCategory::UnsupportedFormat,
            "cook-mesh needs a mosaic-cook built with MOSAIC_ENABLE_IMPORTERS=ON"});
#else
  namespace fs = std::filesystem;
  if (args.size() != 2u && !(args.size() == 4u && args[2] == "--skeleton")) {
    return Invalid("expected <input.fbx|obj> <output.glb> [--skeleton <character>]");
  }
  const fs::path input(args[0]);
  const fs::path output(args[1]);
  if (output.extension() != ".glb") {
    return Invalid("output must end in .glb");
  }

  assets::LoadedMesh mesh;
  if (args.size() == 4u) {
    MOSAIC_TRY_ASSIGN(assets::LoadedMesh character,
                      assets::LoadMeshFromFile(Utf8(fs::path(args[3]))));
    if (!character.skeleton) {
      return Invalid("--skeleton file has no skeleton");
    }
    mesh.skeleton = std::move(character.skeleton);
    MOSAIC_TRY_ASSIGN(mesh.clips, assets::LoadAnimationClipsFromFile(Utf8(input), *mesh.skeleton));
  } else {
    auto loaded = assets::LoadMeshFromFile(Utf8(input));
    if (!loaded) {
      Error error = loaded.error();
      error.message += " (an animation-only file needs --skeleton <character>)";
      return std::unexpected(std::move(error));
    }
    mesh = std::move(*loaded);
  }

  MOSAIC_TRY_ASSIGN(const std::vector<u8> glb, EncodeGlb(mesh));
  /* The runtime loader must accept what was written. */
  if (mesh.vertices.empty()) {
    MOSAIC_TRY(assets::LoadAnimationClipsFromMemory(glb, *mesh.skeleton));
  } else {
    MOSAIC_TRY(assets::LoadMeshFromMemory(glb, "glb"));
  }
  MOSAIC_TRY(CreateParentDirs(output));
  MOSAIC_TRY(WriteFileAtomic(output, glb));
  return "cooked " + input.string() + " (" + std::to_string(mesh.vertices.size()) + " vertices, " +
         std::to_string(mesh.skeleton ? mesh.skeleton->JointCount() : 0u) + " joints, " +
         std::to_string(mesh.clips.size()) + " clips, " + std::to_string(glb.size()) +
         " bytes) -> " + output.string();
#endif
}

} /* namespace mosaic::cook */
