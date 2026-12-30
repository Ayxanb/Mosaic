/* What the renderer does for worlds with many objects and for worlds whose origin moves. */
#include <doctest.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <functional>
#include <memory>
#include <random>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/procedural_mesh.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/transforms.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/ecs/world_origin.hpp>
#include <mosaic/gfx/frame_capture.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx_3d/depth_convention.hpp>
#include <mosaic/gfx_3d/ecs_render_sync.hpp>
#include <mosaic/gfx_3d/forward_3d_pipeline.hpp>
#include <mosaic/gfx_3d/gpu_cull_pass.hpp>
#include <mosaic/gfx_3d/render_passes.hpp>
#include <mosaic/platform/process.hpp>
#include <mosaic/rhi/rhi_device.hpp>

#include "test_stub_shaders.hpp"

namespace {

using namespace mosaic;
using namespace mosaic::gfx_3d;

constexpr ecs::RenderMeshRefComponent kDrawn{.mesh = {1u, 1u}, .material = {1u, 1u}};

/* A device with the engine's shaders, or stand-ins for them on the null backend. */
struct Rig {
  std::unique_ptr<rhi::RhiDevice> device;
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
  test::StubShaders stubs;
  [[nodiscard]] const Assets &Shaders() { return stubs.Get(); }
#else
  Assets assets;
  [[nodiscard]] const Assets &Shaders() { return assets; }
#endif
  gfx::RenderContext ctx;
  GpuScene scene;

  /* False when there is no device to test with. */
  [[nodiscard]] bool Open() {
    auto created = rhi::RhiDevice::Create({});
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
    REQUIRE(created.has_value());
#elif defined(MOSAIC_TEST_HAS_SHADERS)
    if (!created) {
      MESSAGE("Skipping: no RHI device: ", created.error().message);
      return false;
    }
    REQUIRE(assets.MountEngineDefaults(platform::GetExecutablePath()).has_value());
#else
    return false;
#endif
    device = std::move(*created);
    REQUIRE(ctx.Initialize(*device, {.width = 160u, .height = 90u, .create_swapchain = false}));
    return true;
  }

  ~Rig() {
    if (device) {
      ctx.WaitIdle(*device);
      scene.DestroyAll(*device);
      ctx.Destroy(*device);
    }
  }

  /* Returns the number of draws handed to the GPU. */
  u32 Cull(GpuCullPass &pass, GpuCullInput input) {
    u32 submitted = 0u;
    input.scene = &scene;
    input.out_submitted = &submitted;
    auto frame = ctx.BeginFrame(*device);
    REQUIRE(frame.has_value());
    const gfx::GraphHandle draws = pass.AddToGraph(*frame, input);
    frame->AddPass("Consume")
        .ReadBuffer(draws, rhi::PipelineStage::VertexShader)
        .SideEffect(true)
        .Execute([](gfx::RenderPassCtx &) -> VoidResult { return {}; });
    REQUIRE(ctx.EndFrame(*device, *frame).has_value());
    return submitted;
  }

  void CullShadows(CascadeShadowPass &shadows, GpuCullPass &pass,
                   const CascadeShadowData &cascades) {
    auto frame = ctx.BeginFrame(*device);
    REQUIRE(frame.has_value());
    const gfx::GraphHandle atlas =
        shadows.AddToGraph(*frame, {.scene = &scene, .cascades = cascades, .cull = &pass});
    frame->AddPass("Consume")
        .Read(atlas, rhi::ImageLayout::ShaderReadOnly, rhi::PipelineStage::FragmentShader)
        .SideEffect(true)
        .Execute([](gfx::RenderPassCtx &) -> VoidResult { return {}; });
    REQUIRE(ctx.EndFrame(*device, *frame).has_value());
  }

  template <typename T> [[nodiscard]] std::span<const T> Written(rhi::BufferHandle buffer) {
    const auto bytes = device->MapBuffer(buffer);
    REQUIRE(bytes.has_value());
    return {reinterpret_cast<const T *>(bytes->data()), bytes->size() / sizeof(T)};
  }

  /* Pipeline variant, index count, LOD, red of the material, position. */
  using Draw = std::tuple<u32, u32, u32, f32, f32, f32, f32>;

  /* What the tests in cull.slang leave of the buckets, whose commands start at first_draw of the
     indirect buffer. */
  [[nodiscard]] std::vector<Draw> Survivors(const GpuCullPass &pass,
                                            const std::vector<GpuDrawBucket> &buckets,
                                            const glm::mat4 &view_proj, u32 first_draw = 0u,
                                            f32 min_diagonal = 0.0f) {
    const auto commands = Written<GpuCullCommand>(pass.CommandsBuffer());
    const auto instances = Written<GpuInstanceData>(pass.InstancesBuffer());
    const auto objects = Written<GpuObjectData>(pass.ObjectsBuffer());
    const auto planes = ExtractFrustumPlanesReverseZ(view_proj);
    std::vector<Draw> draws;
    for (const GpuDrawBucket &bucket : buckets) {
      for (u32 i = 0u; i < bucket.max_draws; ++i) {
        const GpuCullCommand &command = commands[bucket.indirect_base - first_draw + i];
        if (!IsAabbVisible(planes, command.aabb_min, command.aabb_max) ||
            glm::length(command.aabb_max - command.aabb_min) < min_diagonal)
          continue;
        const GpuInstanceData &instance = instances[command.first_instance];
        const GpuObjectData &object = objects[instance.object_index];
        draws.emplace_back(bucket.pipeline_variant, command.index_count, object.meta.z & 0xFFu,
                           object.base_color.r, instance.model[3].x, instance.model[3].y,
                           instance.model[3].z);
      }
    }
    std::ranges::sort(draws);
    return draws;
  }

  /* 3000 objects and two instanced batches around the origin, with every kind of material, LODs
     and layers. */
  void FillScene() {
    std::array<MeshHandle, 4> meshes{};
    for (u32 i = 0u; i < 4u; ++i) {
      assets::LoadedMesh box = assets::MakeBoxMesh(1.0f, 2.0f, 1.0f);
      box.indices.resize(36u - 6u * i);
      const auto mesh = scene.UploadMesh(*device, box);
      REQUIRE(mesh.has_value());
      meshes[i] = *mesh;
    }
    std::array<GpuMaterial, 6> kinds{};
    kinds[1].double_sided = true;
    kinds[2].blend_mode = gfx::MaterialBlendMode::AlphaClip;
    kinds[3].blend_mode = gfx::MaterialBlendMode::AlphaBlend;
    kinds[4].blend_mode = gfx::MaterialBlendMode::Additive;
    std::array<MaterialHandle, 6> materials{};
    for (u32 i = 0u; i < 6u; ++i) {
      kinds[i].base_color.r = static_cast<f32>(i) / 16.0f;
      const auto material = scene.CreateMaterial(kinds[i]);
      REQUIRE(material.has_value());
      materials[i] = *material;
    }

    std::mt19937 random(7u);
    const auto place = [&random](f32 range) {
      const auto coordinate = [&] {
        return (static_cast<f32>(random() % 20001u) / 10000.0f - 1.0f) * range;
      };
      const f32 x = coordinate();
      const f32 y = 0.1f * coordinate();
      const f32 z = coordinate();
      return glm::rotate(glm::translate(glm::mat4{1.0f}, {x, y, z}), x,
                         glm::normalize(glm::vec3{0.3f, 1.0f, 0.1f}));
    };
    for (u32 i = 0u; i < 3000u; ++i) {
      RenderObject object{.model = place(150.0f),
                          .mesh = meshes[i % 4u],
                          .material = materials[i % 5u],
                          .casts_shadow = i % 7u != 0u,
                          .layer_mask = i % 10u == 0u ? 2u : 1u};
      if (i % 3u == 0u) {
        object.lods[0] = {.mesh = meshes[0], .max_distance = 40.0f};
        object.lods[1] = {.mesh = meshes[3]};
        object.lod_count = 2u;
      }
      scene.Submit(object);
    }
    std::vector<glm::mat4> field;
    for (u32 i = 0u; i < 2000u; ++i)
      field.push_back(place(200.0f));
    const std::array far_away{glm::translate(glm::mat4{1.0f}, {0.0f, 0.0f, 900.0f})};
    scene.SubmitInstanced(meshes[0], materials[1], far_away);
    scene.SubmitInstanced(meshes[1], materials[5], field);
  }
};

} /* namespace */

TEST_SUITE("RenderScale") {

  TEST_CASE("The camera carries the origin of its world") {
    ecs::World world;
    GpuScene scene;
    std::vector<GpuLight> lights;
    EcsFrameInputs inputs{};
    world.SetOrigin({4096.0, 0.0, -1024.0});
    /* Also when the game fills in a camera of its own. */
    CHECK_FALSE(EcsRenderSync::SyncFrame(world, scene, lights, 1.0f, inputs).camera_found);
    CHECK(inputs.camera.world_origin == world.Origin());

    world.Add<ecs::CameraComponent>(world.Create()).active = true;
    world::ShiftOrigin(world, {100.0f, 0.0f, 0.0f});
    RenderCameraDesc camera{};
    REQUIRE(EcsRenderSync::ExtractActiveCamera(world, 1.0f, camera));
    CHECK(camera.world_origin == glm::dvec3{4196.0, 0.0, -1024.0});
  }

  TEST_CASE("Motion vectors reach from the last drawn frame to this one") {
    ecs::World world;
    GpuScene scene;
    const ecs::Entity entity = world.Create();
    ecs::AddTransform(world, entity);
    world.Add<ecs::RenderMeshRefComponent>(entity, kDrawn);
    u64 updates = 0u;
    const auto move_to = [&](f32 x, bool capture_previous) {
      auto &transform = world.Get<ecs::TransformComponent>(entity);
      transform.position.x = x;
      transform.dirty = true;
      world::UpdateTransforms(world, ++updates, capture_previous);
    };
    const auto draw = [&] {
      REQUIRE(EcsRenderSync::SubmitRenderables(world, scene) == 1u);
      return scene.Queue().front();
    };

    move_to(5.0f, true);
    CHECK_FALSE(draw().has_prev_model); /* new, and not coming in from the origin */
    for (const bool capture_previous : {true, false}) {
      CAPTURE(capture_previous);
      move_to(6.0f, capture_previous);
      const RenderObject moved = draw();
      REQUIRE(moved.has_prev_model);
      CHECK(moved.prev_model[3].x == 5.0f);
      CHECK(moved.model[3].x == 6.0f);
      CHECK_FALSE(draw().has_prev_model); /* no update since, as in a paused game */
      move_to(6.0f, capture_previous);
      CHECK_FALSE(draw().has_prev_model); /* an update that leaves it where it is */
      move_to(5.0f, capture_previous);
      (void)draw();
    }

    /* Several updates are one motion if only the first captures. */
    move_to(6.0f, true);
    move_to(7.0f, false);
    CHECK(draw().prev_model[3].x == 5.0f);

    /* The origin moves after an update: only the entity's own motion counts. */
    move_to(9.0f, true);
    world::ShiftOrigin(world, {1000.0f, 0.0f, 0.0f});
    const RenderObject shifted = draw();
    REQUIRE(shifted.has_prev_model);
    CHECK(shifted.model[3].x == -991.0f);
    CHECK(shifted.prev_model[3].x == -993.0f);
    world::ShiftOrigin(world, {-1000.0f, 0.0f, 0.0f});
    CHECK_FALSE(draw().has_prev_model);

    /* Motion while hidden is over when it is shown again. */
    world.Get<ecs::RenderMeshRefComponent>(entity).visible = false;
    move_to(20.0f, false);
    CHECK(EcsRenderSync::SubmitRenderables(world, scene) == 0u);
    world.Get<ecs::RenderMeshRefComponent>(entity).visible = true;
    CHECK_FALSE(draw().has_prev_model);
  }

  TEST_CASE("Leaving out objects before the GPU cull changes nothing that is drawn") {
    Rig rig;
    if (!rig.Open())
      return;
    rig.FillScene();
    auto pass = GpuCullPass::Create(*rig.device, rig.Shaders());
    auto all = GpuCullPass::Create(*rig.device, rig.Shaders());
    REQUIRE(pass.has_value());
    REQUIRE(all.has_value());
    /* With a pipeline of the caller, here the built-in one, the GPU gets every object. */
    all->SetCustomPipeline(all->Pipeline());

    const glm::vec3 eye{3.0f, 4.0f, 60.0f};
    const glm::mat4 view = glm::lookAt(eye, glm::vec3{0.0f}, glm::vec3{0.0f, 1.0f, 0.0f});

    SUBCASE("main view") {
      const glm::mat4 view_proj =
          ReverseZPerspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 120.0f) * view;
      const GpuCullInput input{.view_proj = view_proj, .camera_pos = eye, .layer_mask = 1u};
      const u32 handed_over = rig.Cull(*pass, input);
      CHECK(rig.Cull(*all, input) == 2700u + 2001u);
      const auto opaque = rig.Survivors(*pass, pass->OpaqueBuckets(), view_proj);
      const auto blended = rig.Survivors(*pass, pass->TransparentBuckets(), view_proj);
      CHECK(opaque == rig.Survivors(*all, all->OpaqueBuckets(), view_proj));
      CHECK(blended == rig.Survivors(*all, all->TransparentBuckets(), view_proj));
      CHECK(opaque.size() > 100u);
      CHECK(blended.size() > 10u);
      /* Hardly anything is left for the frustum test on the GPU. */
      CHECK(handed_over <= opaque.size() + blended.size() + 20u);
      CHECK(std::ranges::is_sorted(pass->TransparentBuckets(), std::ranges::greater{},
                                   &GpuDrawBucket::sort_dist_sq));

      GpuCullInput sky = input;
      sky.view_proj = ReverseZPerspective(1.0f, 1.0f, 0.1f, 50.0f) *
                      glm::lookAt(glm::vec3{0.0f, 500.0f, 0.0f}, glm::vec3{0.0f, 900.0f, 0.0f},
                                  glm::vec3{1.0f, 0.0f, 0.0f});
      CHECK(rig.Cull(*pass, sky) == 0u);
      CHECK_FALSE(pass->HasCompactedDraws());
    }

    SUBCASE("shadow cascades") {
      auto shadows =
          CascadeShadowPass::Create(*rig.device, rig.Shaders(), {.cascade_resolution = 512u});
      REQUIRE(shadows.has_value());
      const CascadeShadowData cascades = ComputeCascadeMatrices(
          view, glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 60.0f, glm::vec3{0.3f, -1.0f, 0.2f}, 512u);
      rig.CullShadows(*shadows, *pass, cascades);
      rig.CullShadows(*shadows, *all, cascades);
      REQUIRE(pass->HasCascadeDraws());
      CHECK(pass->LastBatchCount() < all->LastBatchCount() / 2u);
      constexpr std::array<f32, 4> kMinRadius{1.5f, 2.5f, 4.5f, 7.0f}; /* in texels */
      for (u32 c = 0u; c < 4u; ++c) {
        CAPTURE(c);
        const auto casters = [&](const GpuCullPass &cull) {
          return rig.Survivors(cull, cull.CascadeBuckets()[c], cascades.light_vp[c],
                               c * cull.LastBatchCount() / 4u,
                               2.0f * kMinRadius[c] * cascades.texel_sizes[c] + 0.002f);
        };
        CHECK(casters(*pass) == casters(*all));
      }
    }
    rig.ctx.WaitIdle(*rig.device);
  }

#if defined(MOSAIC_RHI_IS_VULKAN) && MOSAIC_RHI_IS_VULKAN
  TEST_CASE("VulkanPass: The picture stays as it is when the origin moves") {
    Rig rig;
    if (!rig.Open())
      return;
    const auto box = rig.scene.UploadMesh(*rig.device, assets::MakeBoxMesh(1.2f, 1.2f, 1.2f));
    const auto material = rig.scene.CreateMaterial({.base_color = {0.9f, 0.6f, 0.2f, 1.0f}});
    REQUIRE((box && material));

    /* The last of eight frames with TAA. In it everything moves by -shift, and the origin that the
       pipeline is told by `told`. */
    const auto last_frame = [&](const glm::vec3 &shift, const glm::dvec3 &told) {
      auto pipeline = Forward3DPipeline::Create(
          *rig.device, rig.Shaders(), {.shadows = false, .clustered_lights = false, .ssao = false});
      REQUIRE(pipeline.has_value());
      gfx::FrameCapture capture;
      constexpr u32 kFrames = 8u;
      for (u32 i = 0u; i < kFrames; ++i) {
        const bool last = i + 1u == kFrames;
        const glm::vec3 offset = last ? shift : glm::vec3{0.0f};
        rig.scene.ClearQueue();
        for (const f32 x : {-2.0f, -1.0f, 0.0f, 1.0f, 2.0f}) {
          const glm::vec3 at = glm::vec3{1.7f * x, 0.2f * x, 0.0f} - offset;
          rig.scene.Submit(
              {.model = glm::rotate(glm::translate(glm::mat4{1.0f}, at), 0.4f + 0.3f * x,
                                    glm::normalize(glm::vec3{0.4f, 1.0f, 0.7f})),
               .mesh = *box,
               .material = *material});
        }
        Forward3DFrameInput in{};
        in.scene = &rig.scene;
        in.camera.position = glm::vec3{0.02f * static_cast<f32>(i), 0.5f, 6.0f} - offset;
        in.camera.view =
            glm::lookAt(in.camera.position, in.camera.position + glm::vec3{0.0f, 0.0f, -1.0f},
                        glm::vec3{0.0f, 1.0f, 0.0f});
        in.camera.proj = ReverseZPerspective(in.camera.fovy_rad, 16.0f / 9.0f, in.camera.near_z,
                                             in.camera.far_z);
        in.camera.world_origin = last ? told : glm::dvec3{0.0};
        in.sky = false;
        in.post.bloom_enabled = false;
        in.aa_mode = AntiAliasingMode::Taa;
        auto frame = rig.ctx.BeginFrame(*rig.device);
        REQUIRE(frame.has_value());
        in.output = frame->Target("Out", rhi::Format::R8G8B8A8_UNORM, 0u, 0u,
                                  rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled |
                                      rhi::TextureUsage::TransferSource);
        REQUIRE(pipeline->AddToGraph(*frame, in).has_value());
        if (last)
          REQUIRE(capture.AddToGraph(*rig.device, *frame, in.output).has_value());
        else /* the graph drops the passes of a frame that nobody uses */
          frame->AddPass("Use")
              .Read(in.output, rhi::ImageLayout::ShaderReadOnly, rhi::PipelineStage::FragmentShader)
              .SideEffect(true)
              .Execute([](gfx::RenderPassCtx &) -> VoidResult { return {}; });
        REQUIRE(rig.ctx.EndFrame(*rig.device, *frame).has_value());
      }
      const auto image = capture.Read();
      REQUIRE(image.has_value());
      const auto pixels = gfx::ToRgba8(*image);
      REQUIRE(pixels.has_value());
      rig.ctx.WaitIdle(*rig.device);
      return *pixels;
    };
    const auto differing = [](const std::vector<u8> &a, const std::vector<u8> &b) {
      REQUIRE(a.size() == b.size());
      u32 count = 0u;
      for (size_t i = 0u; i < a.size(); i += 4u)
        count += std::abs(a[i] - b[i]) > 8 ? 1u : 0u;
      return count;
    };
    const auto drawn = [](const std::vector<u8> &pixels) {
      u32 count = 0u;
      for (size_t i = 0u; i < pixels.size(); i += 4u)
        count += std::abs(pixels[i] - pixels[0]) > 8 ? 1u : 0u;
      return count;
    };

    const glm::vec3 shift{512.0f, 0.0f, -256.0f};
    const auto still = last_frame(glm::vec3{0.0f}, glm::dvec3{0.0});
    CHECK(drawn(still) > 1000u);
    CHECK(differing(still, last_frame(shift, glm::dvec3(shift))) < 10u);
    /* A pipeline that does not hear of it loses its history, which shows at the edges. */
    CHECK(differing(still, last_frame(shift, glm::dvec3{0.0})) > 30u);
  }
#endif

} /* TEST_SUITE("RenderScale") */
