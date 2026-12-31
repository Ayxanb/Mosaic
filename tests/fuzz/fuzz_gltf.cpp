#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/mesh_loader.hpp>

#include "fuzz_mem_zip.hpp"
#include "fuzz_mutator.hpp"

namespace {

/* One joint, so that clip loading reaches channel matching. */
const mosaic::assets::SkeletonAsset &TargetSkeleton() {
  static const mosaic::assets::SkeletonAsset kSkeleton = [] {
    mosaic::assets::SkeletonAsset skeleton;
    skeleton.joint_names = {"root"};
    skeleton.parent_indices = {-1};
    skeleton.inverse_bind_matrices = {glm::mat4(1.0f)};
    skeleton.local_bind_poses = {glm::mat4(1.0f)};
    return skeleton;
  }();
  return kSkeleton;
}

/* The loader picks the container by magic, so one call covers .glb and .gltf. */
void FuzzGltfBytes(std::span<const std::uint8_t> bytes) {
  (void)mosaic::assets::LoadMeshFromMemory(bytes, "gltf");
  (void)mosaic::assets::LoadAnimationClipsFromMemory(bytes, TargetSkeleton());

  /* Only a mounted file may name others: "mesh.bin" exists, and so does the file itself. */
  if (bytes.empty() || bytes.size() > 64u * 1024u)
    return;
  static constexpr std::array<std::uint8_t, 256> kExternal{};
  const std::array<mosaic::fuzz::MemZipEntry, 2> entries{
      {{"m/mesh.gltf", bytes}, {"m/mesh.bin", kExternal}}};
  mosaic::Assets assets;
  if (assets.MountZipMemory("fuzz", mosaic::fuzz::MakeStoredZip(entries), 0))
    (void)mosaic::assets::LoadMesh(assets, "m/mesh.gltf");
}

#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
/* A skinned, animated triangle with every buffer in one data URI. */
constexpr std::string_view kSkinnedTriangle =
    R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],)"
    R"("nodes":[{"name":"Rig","children":[1,2]},{"name":"root"},{"name":"mesh","mesh":0,"skin":0}],)"
    R"("meshes":[{"primitives":[{"attributes":{"POSITION":0,"JOINTS_0":2,"WEIGHTS_0":3},"indices":1}]}],)"
    R"("skins":[{"joints":[1],"inverseBindMatrices":4,"skeleton":1}],)"
    R"("animations":[{"name":"lift","samplers":[{"input":5,"output":6,"interpolation":"LINEAR"}],)"
    R"("channels":[{"sampler":0,"target":{"node":1,"path":"translation"}}]}],)"
    R"("buffers":[{"byteLength":212,"uri":"data:application/octet-stream;base64,)"
    R"(AACAvwAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAAEAAAAAAAAABAAIAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA)"
    R"(AIA/AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAAAAAAAAAAAAAAAIA/AAAAAAAAAAAAAAAAAAAAAAAA)"
    R"(gD8AAAAAAAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAAAAAAIA/AAAAAAAAgD8AAAAAAAAAAAAAAAAAAAAAAACA)"
    R"(PwAAAAA="}],)"
    R"("bufferViews":[{"buffer":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":6},)"
    R"({"buffer":0,"byteOffset":44,"byteLength":24},{"buffer":0,"byteOffset":68,"byteLength":48},)"
    R"({"buffer":0,"byteOffset":116,"byteLength":64},{"buffer":0,"byteOffset":180,"byteLength":8},)"
    R"({"buffer":0,"byteOffset":188,"byteLength":24}],)"
    R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[-1,0,0],"max":[1,2,0]},)"
    R"({"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"},)"
    R"({"bufferView":2,"componentType":5123,"count":3,"type":"VEC4"},)"
    R"({"bufferView":3,"componentType":5126,"count":3,"type":"VEC4"},)"
    R"({"bufferView":4,"componentType":5126,"count":1,"type":"MAT4"},)"
    R"({"bufferView":5,"componentType":5126,"count":2,"type":"SCALAR","min":[0],"max":[1]},)"
    R"({"bufferView":6,"componentType":5126,"count":2,"type":"VEC3"}]})";

constexpr std::string_view kExternalTriangle =
    R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
    R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},"material":0}]}],)"
    R"("materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":0}}}],)"
    R"("textures":[{"source":0}],"images":[{"uri":"tex/a%20b.png"}],)"
    R"("buffers":[{"byteLength":36,"uri":"mesh.bin"}],"bufferViews":[{"buffer":0,"byteLength":36}],)"
    R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[0,0,0]}]})";

/* A triangle whose positions live in the binary chunk. */
constexpr std::string_view kGlbJson =
    R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
    R"("meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],"buffers":[{"byteLength":36}],)"
    R"("bufferViews":[{"buffer":0,"byteLength":36}],)"
    R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]}]})";

void AppendU32(std::vector<std::uint8_t> &out, std::uint32_t value) {
  for (std::uint32_t shift = 0u; shift < 32u; shift += 8u)
    out.push_back(static_cast<std::uint8_t>(value >> shift));
}

std::vector<std::uint8_t> MakeGlb(std::string_view json, std::span<const std::uint8_t> binary) {
  std::string padded(json);
  padded.resize((padded.size() + 3u) & ~std::size_t{3u}, ' ');
  std::vector<std::uint8_t> glb = {'g', 'l', 'T', 'F'};
  AppendU32(glb, 2u);
  const std::size_t binary_chunk = binary.empty() ? 0u : 8u + binary.size();
  AppendU32(glb, static_cast<std::uint32_t>(12u + 8u + padded.size() + binary_chunk));
  AppendU32(glb, static_cast<std::uint32_t>(padded.size()));
  AppendU32(glb, 0x4E4F534Au); /* "JSON" */
  glb.insert(glb.end(), padded.begin(), padded.end());
  if (!binary.empty()) {
    AppendU32(glb, static_cast<std::uint32_t>(binary.size()));
    AppendU32(glb, 0x004E4942u); /* "BIN" */
    glb.insert(glb.end(), binary.begin(), binary.end());
  }
  return glb;
}

std::span<const std::uint8_t> AsBytes(std::string_view text) {
  return {reinterpret_cast<const std::uint8_t *>(text.data()), text.size()};
}

void RunSmokeCorpusOnce() {
  static bool ran = false;
  if (ran)
    return;
  ran = true;

  std::array<std::uint8_t, 36> positions{};
  positions[14] = 0x80u; /* second vertex x = 1.0f */
  positions[15] = 0x3Fu;
  positions[30] = 0x80u; /* third vertex y = 1.0f */
  positions[31] = 0x3Fu;
  const std::vector<std::uint8_t> glb = MakeGlb(kGlbJson, positions);
  const std::vector<std::uint8_t> skinned_glb = MakeGlb(kSkinnedTriangle, {});

  const std::array<std::span<const std::uint8_t>, 2> text_seeds{AsBytes(kSkinnedTriangle),
                                                                AsBytes(kExternalTriangle)};
  mosaic::fuzz::RunMutatedCorpus(0x474C54464A534F4Eull, text_seeds, 1u, 400u, FuzzGltfBytes);
  /* The magic and version stay intact so that mutations reach the chunk parser. */
  const std::array<std::span<const std::uint8_t>, 2> binary_seeds{glb, skinned_glb};
  mosaic::fuzz::RunMutatedCorpus(0x474C4246555A5A31ull, binary_seeds, 8u, 400u, FuzzGltfBytes);
}
#endif

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  FuzzGltfBytes(std::span<const std::uint8_t>(data, size));
#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
  RunSmokeCorpusOnce();
#endif
  return 0;
}
