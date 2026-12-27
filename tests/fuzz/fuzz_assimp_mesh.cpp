#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/mesh_loader.hpp>

#include "fuzz_mem_zip.hpp"
#include "fuzz_mutator.hpp"

namespace {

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

bool LooksLikeFbx(std::span<const std::uint8_t> bytes) noexcept {
  if (bytes.size() < 5u)
    return false;
  const std::string_view head(reinterpret_cast<const char *>(bytes.data()),
                              bytes.size() < 32u ? bytes.size() : 32u);
  return head.starts_with("Kaydara FBX") || head.starts_with("; FBX");
}

void FuzzAssimpBytes(std::span<const std::uint8_t> bytes) {
  if (bytes.empty() || bytes.size() > 256u * 1024u)
    return;
  if (LooksLikeFbx(bytes)) {
    (void)mosaic::assets::LoadMeshFromMemory(bytes, "fbx");
    const std::array<mosaic::fuzz::MemZipEntry, 1> entries{{{"clip.fbx", bytes}}};
    const std::vector<std::uint8_t> zip = mosaic::fuzz::MakeStoredZip(entries);
    mosaic::Assets assets;
    if (assets.MountZipMemory("fuzz", zip, 0)) {
      (void)mosaic::assets::LoadAnimationClips(assets, "clip.fbx", TargetSkeleton());
    }
    return;
  }
  (void)mosaic::assets::LoadMeshFromMemory(bytes, "obj");
  if (bytes.size() <= 16384u) {
    (void)mosaic::assets::LoadMeshFromMemory(bytes, "fbx");
  }
}

#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
std::span<const std::uint8_t> AsBytes(std::string_view sv) noexcept {
  return {reinterpret_cast<const std::uint8_t *>(sv.data()), sv.size()};
}

void RunSmokeCorpusOnce() {
  static bool ran = false;
  if (ran)
    return;
  ran = true;

  static constexpr std::string_view kObjSeed = "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";
  static constexpr std::string_view kAsciiFbxSeed =
      "; FBX 7.4.0 project file\nFBXHeaderExtension: {}\nObjects: {}\n";
  static constexpr std::array<std::uint8_t, 27> kBinFbxSeed = {
      'K', 'a', 'y', 'd', 'a', 'r', 'a',  ' ',  'F',  'B',  'X',  ' ',  'B',  'i',
      'n', 'a', 'r', 'y', ' ', ' ', 0x00, 0x1A, 0x00, 0xE8, 0x1C, 0x00, 0x00,
  };

  const std::array<std::span<const std::uint8_t>, 3> seeds{AsBytes(kObjSeed),
                                                           AsBytes(kAsciiFbxSeed), kBinFbxSeed};
  mosaic::fuzz::RunMutatedCorpus(0x415353494D504D53ull, seeds, 1u, 128u, FuzzAssimpBytes);
}
#endif

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  FuzzAssimpBytes(std::span<const std::uint8_t>(data, size));
#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
  RunSmokeCorpusOnce();
#endif
  return 0;
}
