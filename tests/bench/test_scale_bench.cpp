#include <doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/procedural_mesh.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/transforms.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/ecs/world_origin.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx_3d/depth_convention.hpp>
#include <mosaic/gfx_3d/ecs_render_sync.hpp>
#include <mosaic/gfx_3d/forward_3d_pipeline.hpp>
#include <mosaic/gfx_3d/mesh_assets.hpp>
#include <mosaic/platform/process.hpp>
#include <mosaic/scene/scene.hpp>
#include <mosaic/scene/scene_loader.hpp>
#include <mosaic/serialize/type_registry.hpp>

using namespace mosaic;
using Clock = std::chrono::steady_clock;

/* What a frame costs by the number of loaded objects, and what loading them costs. The numbers are
   reported and never asserted. */

namespace {

constexpr u32 kFrames = 60u;
constexpr f32 kSpacing = 12.0f;

[[nodiscard]] f64 Ms(Clock::time_point from, Clock::time_point to) {
  return std::chrono::duration<f64, std::milli>(to - from).count();
}

[[nodiscard]] f64 Median(std::vector<f64> samples) {
  std::ranges::sort(samples);
  return samples.empty() ? 0.0 : samples[samples.size() / 2u];
}

/* A square field of static boxes around the origin. */
void FillWorld(ecs::World &world, u32 count, std::span<const gfx_3d::MeshHandle> meshes,
               gfx_3d::MaterialHandle material) {
  const u32 side = static_cast<u32>(std::ceil(std::sqrt(static_cast<f32>(count))));
  const f32 half = 0.5f * static_cast<f32>(side) * kSpacing;
  for (u32 i = 0u; i < count; ++i) {
    const ecs::Entity entity = world.Create();
    auto &transform = ecs::AddTransform(world, entity);
    transform.position = {static_cast<f32>(i % side) * kSpacing - half, 0.5f,
                          static_cast<f32>(i / side) * kSpacing - half};
    world.Add<ecs::RenderMeshRefComponent>(
        entity,
        ecs::RenderMeshRefComponent{.mesh = meshes[i % meshes.size()], .material = material});
  }
}

} /* namespace */

TEST_CASE("scale: frame cost by loaded objects (report-only)") {
  auto created = rhi::RhiDevice::Create({.presentation_window = {}, .validation = false});
  if (!created) {
    std::printf("[scale] skipped, no device: %s\n", created.error().message.c_str());
    return;
  }
  const std::unique_ptr<rhi::RhiDevice> device = std::move(*created);
  Assets assets;
  REQUIRE(assets.MountEngineDefaults(platform::GetExecutablePath()).has_value());
  gfx::RenderContext context;
  REQUIRE(context.Initialize(*device, {.width = 1280u, .height = 720u, .create_swapchain = false}));
  auto pipeline = gfx_3d::Forward3DPipeline::Create(*device, assets);
  REQUIRE(pipeline.has_value());

  std::printf("[scale] median ms per frame on the CPU, field of boxes %.0f m apart\n",
              static_cast<f64>(kSpacing));
  std::printf("  %-8s %-10s %-10s %-10s %-10s\n", "objects", "transforms", "sync", "render",
              "frame");
  for (const u32 count : {1000u, 10000u, 50000u, 100000u}) {
    ecs::World world;
    gfx_3d::GpuScene scene;
    REQUIRE(scene.EnableMegaBuffer(*device).has_value());
    std::vector<gfx_3d::MeshHandle> meshes;
    for (u32 i = 0u; i < 16u; ++i) {
      auto mesh = scene.UploadMesh(
          *device, assets::MakeBoxMesh(1.0f, 1.0f + 0.1f * static_cast<f32>(i), 1.0f));
      REQUIRE(mesh.has_value());
      meshes.push_back(*mesh);
    }
    auto material = scene.CreateMaterial({});
    REQUIRE(material.has_value());
    FillWorld(world, count, meshes, *material);

    std::vector<gfx_3d::GpuLight> lights;
    gfx_3d::EcsFrameInputs inputs{};
    inputs.camera.position = {0.0f, 6.0f, 0.0f};
    inputs.camera.near_z = 0.1f;
    inputs.camera.far_z = 1000.0f;
    inputs.camera.view = glm::lookAt(inputs.camera.position, glm::vec3{0.0f, 2.0f, -20.0f},
                                     glm::vec3{0.0f, 1.0f, 0.0f});
    inputs.camera.proj =
        gfx_3d::ReverseZPerspective(inputs.camera.fovy_rad, 1280.0f / 720.0f, 0.1f, 1000.0f);

    std::vector<f64> transforms, sync, render, total;
    for (u32 frame_index = 0u; frame_index < kFrames; ++frame_index) {
      const auto start = Clock::now();
      world::UpdateTransforms(world, frame_index);
      const auto transformed = Clock::now();
      const auto camera = inputs.camera;
      (void)gfx_3d::EcsRenderSync::SyncFrame(world, scene, lights, 1280.0f / 720.0f, inputs);
      inputs.camera = camera;
      const auto synced = Clock::now();
      auto frame = context.BeginFrame(*device);
      REQUIRE(frame.has_value());
      const auto begun = Clock::now(); /* leaves out waiting for the GPU */
      gfx_3d::Forward3DFrameInput in{};
      in.scene = &scene;
      in.camera = inputs.camera;
      in.sun = inputs.sun;
      in.output = frame->Target("ScaleBench", rhi::Format::R8G8B8A8_UNORM, 0u, 0u,
                                rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled);
      REQUIRE(pipeline->AddToGraph(*frame, in).has_value());
      /* The graph drops every pass whose result nobody uses. */
      frame->AddPass("Use")
          .Read(in.output, rhi::ImageLayout::ShaderReadOnly, rhi::PipelineStage::FragmentShader)
          .SideEffect(true)
          .Execute([](gfx::RenderPassCtx &) -> VoidResult { return {}; });
      REQUIRE(context.EndFrame(*device, *frame).has_value());
      const auto end = Clock::now();
      transforms.push_back(Ms(start, transformed));
      sync.push_back(Ms(transformed, synced));
      render.push_back(Ms(begun, end));
      total.push_back(Ms(start, synced) + Ms(begun, end));
    }
    std::printf("  %-8u %-10.2f %-10.2f %-10.2f %-10.2f\n", count, Median(transforms), Median(sync),
                Median(render), Median(total));
    context.WaitIdle(*device);
    pipeline->ResetHistory();
    scene.DestroyAll(*device);
  }
}

TEST_CASE("scale: binding mesh assets by loaded entities (report-only)") {
  auto created = rhi::RhiDevice::Create({.presentation_window = {}, .validation = false});
  if (!created) {
    std::printf("[scale] skipped, no device: %s\n", created.error().message.c_str());
    return;
  }
  const std::unique_ptr<rhi::RhiDevice> device = std::move(*created);
  Assets assets;
  std::printf("[scale] median ms of MeshAssets::Update when nothing changes, and of Unload\n");
  for (const u32 count : {1000u, 10000u, 50000u, 100000u}) {
    ecs::World world;
    gfx_3d::GpuScene scene;
    auto meshes = gfx_3d::MeshAssets::Create(*device, scene, assets);
    REQUIRE(meshes.has_value());
    constexpr const char *kShapes[] = {"shape:box", "shape:sphere", "shape:cylinder"};
    for (u32 i = 0u; i < count; ++i) {
      const ecs::Entity entity = world.Create();
      ecs::AddTransform(world, entity);
      ecs::MeshAssetComponent component{};
      component.mesh.path = kShapes[i % std::size(kShapes)];
      world.Add<ecs::MeshAssetComponent>(entity, std::move(component));
    }
    do {
      REQUIRE(meshes->Update(world).has_value());
    } while (meshes->PendingCount() > 0u);
    std::vector<f64> update, unload;
    for (u32 run = 0u; run < 15u; ++run) {
      const auto start = Clock::now();
      REQUIRE(meshes->Update(world).has_value());
      const auto updated = Clock::now();
      meshes->Unload(world);
      update.push_back(Ms(start, updated));
      unload.push_back(Ms(updated, Clock::now()));
    }
    std::printf("  %-8u %-10.2f %-10.2f\n", count, Median(update), Median(unload));
    meshes->Clear();
    scene.DestroyAll(*device);
  }
}

TEST_CASE("scale: time on the main thread to load and unload a scene (report-only)") {
  serialize::TypeRegistry types;
  std::printf(
      "[scale] ms on the main thread for a scene file, next to a world of 50000 entities\n");
  std::printf("  %-10s %-12s %-14s %-14s %-14s\n", "entities", "all at once", "longest load",
              "transforms", "longest unload");
  for (const u32 count : {500u, 2000u, 8000u}) {
    std::string text;
    {
      ecs::World source;
      std::vector<ecs::Entity> entities;
      for (u32 i = 0u; i < count; ++i) {
        const ecs::Entity entity = source.Create();
        ecs::AddTransform(source, entity).position = {static_cast<f32>(i), 0.0f, 0.0f};
        source.Add<ecs::NameComponent>(entity).Set("Rock");
        entities.push_back(entity);
      }
      auto document = scene::SerializeScene(source, entities, types);
      REQUIRE(document.has_value());
      text = document->Dump();
    }
    std::vector<f64> at_once;
    for (u32 run = 0u; run < 9u; ++run) {
      ecs::World world;
      const auto start = Clock::now();
      REQUIRE(scene::InstantiateSceneFromJsonText(world, text, types).has_value());
      at_once.push_back(Ms(start, Clock::now()));
    }

    ecs::World world;
    for (u32 i = 0u; i < 50'000u; ++i)
      ecs::AddTransform(world, world.Create());
    world::UpdateTransforms(world, 1u);
    world::UpdateTransforms(world, 2u);
    scene::SceneLoader loader(world, types,
                              [&](std::string_view) { return JsonValue::Parse(text); });
    /* The longest of the updates that one load, or one unload, takes. */
    const auto longest = [&] {
      f64 worst = 0.0;
      while (loader.IsBusy()) {
        const auto start = Clock::now();
        loader.Update();
        worst = std::max(worst, Ms(start, Clock::now()));
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      return worst;
    };
    std::vector<f64> load, transforms, unload;
    for (u32 run = 0u; run < 9u; ++run) {
      const scene::SceneHandle scene = loader.Load("scene");
      load.push_back(longest());
      REQUIRE(loader.Status(scene) == scene::SceneStatus::Loaded);
      const auto start = Clock::now();
      world::UpdateTransforms(world, 3u + run);
      transforms.push_back(Ms(start, Clock::now()));
      loader.Unload(scene);
      unload.push_back(longest());
    }
    std::printf("  %-10u %-12.2f %-14.2f %-14.2f %-14.2f\n", count, Median(at_once), Median(load),
                Median(transforms), Median(unload));
  }
}

TEST_CASE("scale: moving the origin (report-only)") {
  std::printf("[scale] median ms of ShiftOrigin\n");
  for (const u32 count : {10'000u, 100'000u}) {
    ecs::World world;
    for (u32 i = 0u; i < count; ++i)
      ecs::AddTransform(world, world.Create());
    std::vector<f64> samples;
    for (u32 run = 0u; run < 15u; ++run) {
      const auto start = Clock::now();
      world::ShiftOrigin(world, {1000.0f, 0.0f, -500.0f});
      samples.push_back(Ms(start, Clock::now()));
    }
    std::printf("  %-8u %-10.2f\n", count, Median(samples));
  }
}
