#include <doctest.h>
#include <array>
#include <cmath>
#include <memory>
#include <vector>
#include <glm/gtc/quaternion.hpp>
#include <mosaic/anim_gfx/gpu_skinning_runtime.hpp>
#include <mosaic/animation/animation_system.hpp>
#include <mosaic/animation/components.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/gfx_3d/gpu_scene.hpp>
#include <mosaic/gfx/render_context.hpp>

#include "test_stub_shaders.hpp"

TEST_CASE("RootMotion preserves valid yaw across quaternion hemisphere flips") {
  mosaic::ecs::World world;
  const mosaic::ecs::Entity entity = world.Create();
  world.Add<mosaic::ecs::TransformComponent>(entity);

  auto &skel_comp = world.Add<mosaic::ecs::SkeletonComponent>(entity);
  skel_comp.skeleton.joint_names = {"root"};
  skel_comp.skeleton.parent_indices = {-1};
  skel_comp.skeleton.local_bind_poses = {glm::mat4(1.0f)};
  skel_comp.skeleton.inverse_bind_matrices = {glm::mat4(1.0f)};
  skel_comp.skeleton.global_inverse = glm::mat4(1.0f);

  constexpr f32 kExpectedYaw = 0.25f;
  mosaic::assets::AnimationClip clip;
  clip.name = "Turn";
  clip.duration = 1.0f;
  mosaic::assets::JointTrack root_track;
  root_track.joint_index = 0u;
  root_track.rot_times = {0.0f, 1.0f};
  root_track.rotations = {
      glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
      glm::angleAxis(kExpectedYaw * 2.0f, glm::vec3(0.0f, 1.0f, 0.0f)),
  };
  clip.tracks.push_back(std::move(root_track));

  auto &anim = world.Add<mosaic::ecs::AnimatorComponent>(entity);
  anim.clips.push_back(std::move(clip));
  anim.current_clip = 0u;
  anim.time = 0.0f;
  anim.speed = 1.0f;
  anim.looping = false;
  anim.playing = true;
  anim.apply_root_rotation = true;
  /* Seed prev_root_rot in the opposite hemisphere (-1, 0, 0, 0) so
     cur_rot * inverse(prev_root_rot) produces dq.w < 0. Without hemisphere
     normalization, 2 * atan2(dq.y, dq.w) wraps past +-1 rad and zeroes yaw. */
  anim.prev_root_rot = glm::quat(-1.0f, 0.0f, 0.0f, 0.0f);
  anim.has_prev_root = true;

  mosaic::animation::UpdateAnimation(world, 0.5f);

  const glm::quat dq = anim.root_motion_rotation;
  CHECK(dq.w > 0.0f);
  const f32 extracted_yaw = 2.0f * std::atan2(dq.y, dq.w);
  CHECK(extracted_yaw == doctest::Approx(kExpectedYaw).epsilon(0.01f));
}

#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL

TEST_CASE("GpuSkinningPass alternates the skinned buffers and exposes the previous frame") {
  using namespace mosaic;
  auto device_res = rhi::RhiDevice::Create({});
  REQUIRE(device_res.has_value());
  rhi::RhiDevice &device = **device_res;
  gfx::RenderContext ctx;
  REQUIRE(ctx.Initialize(device, {.width = 64u, .height = 64u, .create_swapchain = false}));
  const test::StubShaders shaders;
  auto pass = anim_gfx::GpuSkinningPass::Create(device, shaders.Get());
  REQUIRE(pass.has_value());

  const std::array<assets::MeshVertex, 3> vertices{};
  const std::array<assets::MeshSkinWeight, 3> weights{};
  const std::array<u32, 3> indices = {0u, 1u, 2u};
  anim_gfx::GpuSkinnedMesh mesh;
  REQUIRE(mesh.Create(device, vertices, weights, indices, 1u).has_value());

  const std::array<glm::mat4, 1> pose = {glm::mat4(1.0f)};
  const std::array<anim_gfx::GpuSkinningEntry, 1> entries = {{{&mesh, pose}}};
  const auto skin_one_frame = [&] {
    auto frame = ctx.BeginFrame(device);
    REQUIRE(frame.has_value());
    const auto outputs = pass->AddToGraph(*frame, {.entries = entries});
    REQUIRE(outputs.size() == 1u);
    CHECK(frame->Buffer(outputs[0]) == mesh.SkinnedVertexBuffer());
    REQUIRE(ctx.EndFrame(device, *frame).has_value());
  };

  skin_one_frame();
  const rhi::BufferHandle first = mesh.SkinnedVertexBuffer();
  CHECK(mesh.PreviousSkinnedVertexSlot() == 0u);

  skin_one_frame();
  const rhi::BufferHandle second = mesh.SkinnedVertexBuffer();
  const u32 first_slot = mesh.PreviousSkinnedVertexSlot();
  CHECK(second != first);
  CHECK(first_slot != 0u);
  CHECK(first_slot == *device.GetBindlessIndex(first, rhi::DescriptorTable::StorageBuffer));

  skin_one_frame();
  const rhi::BufferHandle third = mesh.SkinnedVertexBuffer();
  CHECK(third != first);
  CHECK(third != second);
  CHECK(mesh.PreviousSkinnedVertexSlot() ==
        *device.GetBindlessIndex(second, rhi::DescriptorTable::StorageBuffer));

  skin_one_frame();
  const rhi::BufferHandle fourth = mesh.SkinnedVertexBuffer();
  CHECK(fourth != first);
  CHECK(fourth != second);
  CHECK(fourth != third);
  CHECK(mesh.PreviousSkinnedVertexSlot() ==
        *device.GetBindlessIndex(third, rhi::DescriptorTable::StorageBuffer));

  skin_one_frame();
  CHECK(mesh.SkinnedVertexBuffer() == first);
  CHECK(mesh.PreviousSkinnedVertexSlot() ==
        *device.GetBindlessIndex(fourth, rhi::DescriptorTable::StorageBuffer));

  /* A frame that is never submitted must not count as history. */
  {
    auto frame = ctx.BeginFrame(device);
    REQUIRE(frame.has_value());
    CHECK(pass->AddToGraph(*frame, {.entries = entries}).size() == 1u);
    frame->Fail(Error{ErrorCategory::InvalidArgument, "abandoned"});
    CHECK_FALSE(ctx.EndFrame(device, *frame).has_value());
  }
  skin_one_frame();
  CHECK(mesh.SkinnedVertexBuffer() == second);
  CHECK(mesh.PreviousSkinnedVertexSlot() ==
        *device.GetBindlessIndex(first, rhi::DescriptorTable::StorageBuffer));

  gfx_3d::GpuScene scene;
  const std::array<assets::SubMesh, 1> outside = {
      {{.name = "tail", .first_index = 1u, .index_count = 3u}}};
  CHECK_FALSE(mesh.RegisterWith(scene, outside, glm::vec3{-1.0f}, glm::vec3{1.0f}).has_value());
  CHECK(mesh.Parts().empty());
  const std::array<assets::SubMesh, 2> submeshes = {
      {{.first_index = 0u, .index_count = 1u, .material_index = 4u},
       {.first_index = 1u, .index_count = 2u, .material_index = 7u}}};
  REQUIRE(mesh.RegisterWith(scene, submeshes, glm::vec3{-1.0f}, glm::vec3{1.0f}).has_value());
  REQUIRE(mesh.Parts().size() == 2u);
  const gfx_3d::MeshHandle part = mesh.Parts()[1].mesh;
  CHECK(scene.GetMesh(part)->first_index == 1u);
  CHECK(scene.GetMesh(part)->index_count == 2u);

  /* Skinning moves every part to its new output without being told. */
  skin_one_frame();
  CHECK(mesh.SkinnedVertexBuffer() == third);
  for (const auto &each : mesh.Parts()) {
    CHECK(scene.GetMesh(each.mesh)->vertex_buffer == third);
    CHECK(scene.GetMesh(each.mesh)->vertex_buffer_slot == mesh.SkinnedVertexBufferSlot());
  }
  std::vector<u32> materials;
  mesh.Submit(scene, {}, [&materials](u32 index) {
    materials.push_back(index);
    return gfx_3d::MaterialHandle{};
  });
  CHECK(materials == std::vector<u32>{4u, 7u});
  CHECK_FALSE(scene.SetExternalMeshVertexBuffer({}, second).has_value());

  ctx.WaitIdle(device);
  scene.DestroyAll(device);
  mesh.Destroy(device);
  CHECK_FALSE(mesh.IsValid());
  pass->Destroy();
  CHECK_FALSE(pass->IsValid());
  ctx.Destroy(device);
}

#endif
