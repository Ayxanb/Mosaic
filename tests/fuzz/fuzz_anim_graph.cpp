#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include <mosaic/animation/anim_graph.hpp>
#include <mosaic/assets/assets.hpp>

#include "fuzz_mem_zip.hpp"
#include "fuzz_mutator.hpp"

namespace {

const mosaic::assets::SkeletonAsset &TestSkeleton() {
  static const mosaic::assets::SkeletonAsset kSkel = [] {
    mosaic::assets::SkeletonAsset s;
    s.joint_names = {"root", "child"};
    s.parent_indices = {-1, 0};
    s.inverse_bind_matrices = {glm::mat4(1.0f), glm::mat4(1.0f)};
    s.local_bind_poses = {glm::mat4(1.0f), glm::mat4(1.0f)};
    return s;
  }();
  return kSkel;
}

std::vector<mosaic::assets::AnimationClip> MakeTestClips() {
  mosaic::assets::AnimationClip clip;
  clip.name = "Walk";
  clip.duration = 1.0f;
  return {clip};
}

void FuzzAnimGraphBytes(std::span<const std::uint8_t> bytes) {
  if (bytes.empty() || bytes.size() > 256u * 1024u)
    return;
  const std::array<mosaic::fuzz::MemZipEntry, 2> entries{{
      {"g.animgraph", bytes},
      {"e.animevents", bytes},
  }};
  const std::vector<std::uint8_t> zip = mosaic::fuzz::MakeStoredZip(entries);
  mosaic::Assets assets;
  if (!assets.MountZipMemory("fuzz", zip, 0))
    return;

  if (auto graph = mosaic::animation::LoadGraph(assets, "g.animgraph"); graph.has_value()) {
    (void)mosaic::animation::ValidateGraph(*graph);
    if (auto def = mosaic::animation::Compile(*graph);
        def.has_value() && def->NodeCount() <= 256u) {
      mosaic::animation::AnimGraphContext ctx;
      auto clips = MakeTestClips();
      mosaic::animation::Evaluate(*def, ctx, TestSkeleton(), clips, 0.016f);
      mosaic::animation::Evaluate(*def, ctx, TestSkeleton(), clips, 0.016f);
    }
  }

  auto clips = MakeTestClips();
  (void)mosaic::animation::LoadAnimationEvents(assets, "e.animevents", clips);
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

  static constexpr std::string_view kGraphSeed =
      R"({"version":2,"result_node":0,"variables":[{"name":"blend","type":0,"value":[0.5,0,0,0]}],)"
      R"("nodes":[{"kind":0,"name":"Result","inputs":[3]},)"
      R"({"kind":1,"name":"Walk","clip":"Walk","loop":true,"speed":1.0},)"
      R"({"kind":11,"name":"Ref"},)"
      R"({"kind":2,"name":"Blend","inputs":[1,2],"weight_var":"blend"}],)"
      R"("masks":[{"name":"upper","default_weight":0,"entries":[{"joint":"child","weight":1,"include_descendants":true}]}],)"
      R"("sub_graphs":[]})";
  static constexpr std::string_view kStateMachineSeed =
      R"({"version":2,"result_node":0,"variables":[{"name":"go","type":3,"value":[0,0,0,0]}],)"
      R"("nodes":[{"kind":0,"name":"Result","inputs":[3]},)"
      R"({"kind":1,"name":"A","clip":"Walk"},)"
      R"({"kind":11,"name":"B"},)"
      R"({"kind":5,"name":"SM","inputs":[1,2],"default_state":0,)"
      R"("states":[{"name":"Idle"},{"name":"Move"}],)"
      R"("transitions":[{"from":0,"to":1,"duration":0.1,"exit_time":0.0,"mode":0,)"
      R"("conditions":[{"var":"go","op":8,"value":0}]}]}]})";
  static constexpr std::string_view kEventsSeed =
      R"([{"clip":"Walk","events":[{"time":0.25,"name":"step","payload":"left"}]}])";
  static constexpr std::string_view kBadEnumSeed =
      R"({"version":2,"result_node":0,"nodes":[{"kind":999,"inputs":[0,4294967295]}]})";

  const std::array<std::span<const std::uint8_t>, 4> seeds{
      AsBytes(kGraphSeed), AsBytes(kStateMachineSeed), AsBytes(kEventsSeed), AsBytes(kBadEnumSeed)};
  mosaic::fuzz::RunMutatedCorpus(0x414E494D47525048ull, seeds, 1u, 320u, FuzzAnimGraphBytes);
}
#endif

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  FuzzAnimGraphBytes(std::span<const std::uint8_t>(data, size));
#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
  RunSmokeCorpusOnce();
#endif
  return 0;
}
