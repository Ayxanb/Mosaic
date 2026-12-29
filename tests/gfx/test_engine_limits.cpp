#include <doctest.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include <mosaic/assets/async_asset_loader.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/gfx_3d/depth_convention.hpp>
#include <mosaic/gfx_3d/ecs_render_sync.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/scene/prefab.hpp>
#include <mosaic/scene/scene.hpp>
#include <mosaic/ecs/transforms.hpp>
#include <mosaic/ecs/world_hierarchy.hpp>

namespace {

using namespace mosaic;
using namespace mosaic::gfx_3d;

bool IsVec3Finite(const glm::vec3 &v) {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool IsVec4Finite(const glm::vec4 &v) {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::isfinite(v.w);
}

bool IsMat4Finite(const glm::mat4 &m) {
  for (int c = 0; c < 4; ++c) {
    if (!IsVec4Finite(m[c])) {
      return false;
    }
  }
  return true;
}

bool Vec3Near(const glm::vec3 &a, const glm::vec3 &b, f32 eps = 1e-3f) {
  return std::abs(a.x - b.x) <= eps && std::abs(a.y - b.y) <= eps && std::abs(a.z - b.z) <= eps;
}

bool QuatNear(const glm::quat &a, const glm::quat &b, f32 eps = 1e-4f) {
  const f32 dot = std::abs(glm::dot(a, b));
  return dot >= (1.0f - eps);
}

bool Mat4Near(const glm::mat4 &a, const glm::mat4 &b, f32 eps = 1e-4f) {
  for (int c = 0; c < 4; ++c) {
    for (int r = 0; r < 4; ++r) {
      if (std::abs(a[c][r] - b[c][r]) > eps) {
        return false;
      }
    }
  }
  return true;
}

struct ExpectedTransform {
  glm::vec3 position{0.0f};
  glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
  glm::vec3 scale{1.0f};
};

} /* namespace */

TEST_SUITE("EngineLimits") {

  TEST_CASE("ECS and render sync handle 20,000 renderables, 128 lights, and "
            "Reverse-Z camera cleanly") {
    constexpr u32 kMeshEntityCount = 20000u;
    constexpr u32 kLightEntityCount = 128u;
    constexpr f32 kAspect = 16.0f / 9.0f;

    ecs::World world;
    GpuScene scene;
    std::vector<GpuLight> lights;
    EcsFrameInputs frame{};

    for (u32 i = 0u; i < kMeshEntityCount; ++i) {
      const ecs::Entity e = world.Create();
      auto &tr = ecs::AddTransform(world, e);
      const f32 gx = static_cast<f32>(i % 200u) * 2.5f;
      const f32 gy = static_cast<f32>((i / 200u) % 10u) * 1.25f;
      const f32 gz = static_cast<f32>(i / 2000u) * -3.0f;
      tr.position = glm::vec3{gx, gy, gz};
      tr.rotation =
          glm::angleAxis(glm::radians(static_cast<f32>(i % 360u)), glm::vec3{0.0f, 1.0f, 0.0f});
      const f32 s = 0.5f + static_cast<f32>(i % 5u) * 0.25f;
      tr.scale = glm::vec3{s, s, s};

      auto &ref = world.Add<ecs::RenderMeshRefComponent>(e);
      ref.mesh = {i % 16u, 1u};
      ref.material = {i % 8u, 1u};
      ref.visible = true;
      ref.casts_shadow = ((i & 1u) == 0u);
      ref.layer_mask = 0xFFFFFFFFu;
    }

    for (u32 i = 0u; i < kLightEntityCount; ++i) {
      const ecs::Entity e = world.Create();
      auto &tr = ecs::AddTransform(world, e);
      tr.position =
          glm::vec3{static_cast<f32>(i % 16u) * 10.0f, 6.0f, static_cast<f32>(i / 16u) * -10.0f};
      tr.rotation = glm::angleAxis(glm::radians(-45.0f), glm::vec3{1.0f, 0.0f, 0.0f});

      auto &lc = world.Add<ecs::LightComponent>(e);
      lc.type = ((i & 1u) == 0u) ? rhi::LightType::POINT : rhi::LightType::SPOT;
      lc.color = glm::vec3{1.0f, 0.85f, 0.7f};
      lc.intensity = 2.0f + static_cast<f32>(i % 4u);
      lc.range = 12.0f + static_cast<f32>(i % 8u) * 2.0f;
      lc.inner_cone_angle = glm::radians(18.0f);
      lc.outer_cone_angle = glm::radians(32.0f);
      lc.enabled = true;
    }

    const ecs::Entity e_cam = world.Create();
    auto &cam_tr = ecs::AddTransform(world, e_cam);
    cam_tr.position = glm::vec3{25.0f, 18.0f, 42.0f};
    auto &cam = world.Add<ecs::CameraComponent>(e_cam);
    cam.active = true;
    cam.priority = 10;
    cam.fov = glm::radians(60.0f);
    cam.near_plane = 0.25f;
    cam.far_plane = 1000.0f;

    world::UpdateTransforms(world, 1u);

    const EcsSyncStats stats = EcsRenderSync::SyncFrame(world, scene, lights, kAspect, frame);

    CHECK(stats.renderables_submitted == kMeshEntityCount);
    CHECK(stats.lights_extracted == kLightEntityCount);
    CHECK(stats.camera_found == true);
    REQUIRE(scene.Queue().size() == kMeshEntityCount);
    REQUIRE(lights.size() == kLightEntityCount);
    CHECK(frame.lights.size() == kLightEntityCount);
    CHECK(frame.lights.data() == lights.data());

    const auto *cam_wt = world.TryGetConst<ecs::WorldTransformComponent>(e_cam);
    REQUIRE(cam_wt != nullptr);
    CHECK(IsMat4Finite(frame.camera.view));
    CHECK(IsMat4Finite(frame.camera.proj));
    CHECK(Vec3Near(frame.camera.position, glm::vec3{25.0f, 18.0f, 42.0f}));
    CHECK(Mat4Near(frame.camera.view, glm::inverse(cam_wt->world)));
    CHECK(Mat4Near(frame.camera.proj,
                   ReverseZPerspective(glm::radians(60.0f), kAspect, 0.25f, 1000.0f)));
    CHECK(doctest::Approx(frame.camera.near_z).epsilon(1e-5f) == 0.25f);
    CHECK(doctest::Approx(frame.camera.far_z).epsilon(1e-5f) == 1000.0f);

    bool all_matrices_finite = true;
    for (const RenderObject &obj : scene.Queue()) {
      if (!IsMat4Finite(obj.model)) {
        all_matrices_finite = false;
        break;
      }
    }
    CHECK(all_matrices_finite);

    bool all_lights_finite = true;
    for (const GpuLight &gl : lights) {
      if (!IsVec4Finite(gl.pos_range) || !IsVec4Finite(gl.color_intensity) ||
          !IsVec4Finite(gl.dir_cos_outer)) {
        all_lights_finite = false;
        break;
      }
    }
    CHECK(all_lights_finite);
  }

  TEST_CASE("Deep hierarchy and nested prefab instantiation scale to 500 "
            "assemblies (1,500 entities)") {
    constexpr u32 kInstanceCount = 500u;
    constexpr u32 kEntitiesPerInstance = 3u;

    serialize::TypeRegistry registry;
    scene::PrefabRegistry prefabs;

    auto barrel_pod_doc = JsonValue::Parse(R"json({
      "schema_version": 1,
      "entities": [
        {"parent": null, "components": {
          "name": {"version": 1, "data": {"name": "PodMount"}},
          "transform": {"version": 1, "data": {"position": [0.0, 0.0, 0.0]}}}},
        {"parent": 0, "components": {
          "name": {"version": 1, "data": {"name": "BarrelTip"}},
          "transform": {"version": 1, "data": {"position": [0.0, 0.0, 3.0]}}}}
      ]})json");
    auto turret_assembly_doc = JsonValue::Parse(R"json({
      "schema_version": 1,
      "entities": [
        {"parent": null, "components": {
          "name": {"version": 1, "data": {"name": "TurretBase"}},
          "transform": {"version": 1, "data": {"position": [0.0, 0.0, 0.0]}}}},
        {"parent": 0, "prefab": "barrel_pod", "position": [0.0, 2.0, 0.0]}
      ]})json");
    REQUIRE(barrel_pod_doc.has_value());
    REQUIRE(turret_assembly_doc.has_value());

    REQUIRE(prefabs.RegisterPrefab("barrel_pod", std::move(*barrel_pod_doc)).has_value());
    REQUIRE(prefabs.RegisterPrefab("turret_assembly", std::move(*turret_assembly_doc)).has_value());

    ecs::World world;
    std::vector<scene::PrefabInstanceResult> instances;
    instances.reserve(kInstanceCount);
    std::vector<glm::vec3> expected_roots;
    expected_roots.reserve(kInstanceCount);

    for (u32 i = 0u; i < kInstanceCount; ++i) {
      const glm::vec3 base_pos{static_cast<f32>(i) * 4.0f, 1.5f, -static_cast<f32>(i % 25u) * 2.0f};
      expected_roots.push_back(base_pos);

      scene::PrefabInstanceOptions opts{};
      opts.override_position = true;
      opts.position = base_pos;
      opts.name_prefix = "Unit_" + std::to_string(i) + "_";

      auto inst = scene::InstantiatePrefab(world, "turret_assembly", prefabs, registry, opts);
      REQUIRE(inst.has_value());
      REQUIRE(inst->entities.size() == kEntitiesPerInstance);
      instances.push_back(std::move(*inst));
    }

    CHECK(world.EntityCount() == static_cast<std::size_t>(kInstanceCount) * kEntitiesPerInstance);

    world::UpdateTransforms(world, 1u);

    bool all_positions_valid = true;
    bool all_names_valid = true;
    bool all_links_valid = true;

    for (u32 i = 0u; i < kInstanceCount; ++i) {
      const auto &inst = instances[i];
      const ecs::Entity base_e = inst.entities[0];
      const ecs::Entity pod_e = inst.entities[1];
      const ecs::Entity tip_e = inst.entities[2];

      const auto *pod_hi = world.TryGetConst<ecs::HierarchyComponent>(pod_e);
      const auto *tip_hi = world.TryGetConst<ecs::HierarchyComponent>(tip_e);
      if (!pod_hi || !tip_hi || pod_hi->parent != base_e || tip_hi->parent != pod_e) {
        all_links_valid = false;
        break;
      }

      const std::string prefix = "Unit_" + std::to_string(i) + "_";
      const auto *base_nc = world.TryGetConst<ecs::NameComponent>(base_e);
      const auto *pod_nc = world.TryGetConst<ecs::NameComponent>(pod_e);
      const auto *tip_nc = world.TryGetConst<ecs::NameComponent>(tip_e);
      if (!base_nc || !pod_nc || !tip_nc || base_nc->Get() != (prefix + "TurretBase") ||
          pod_nc->Get() != (prefix + "PodMount") || tip_nc->Get() != (prefix + "BarrelTip")) {
        all_names_valid = false;
        break;
      }

      const auto *base_wt = world.TryGetConst<ecs::WorldTransformComponent>(base_e);
      const auto *pod_wt = world.TryGetConst<ecs::WorldTransformComponent>(pod_e);
      const auto *tip_wt = world.TryGetConst<ecs::WorldTransformComponent>(tip_e);
      if (!base_wt || !pod_wt || !tip_wt) {
        all_positions_valid = false;
        break;
      }

      const glm::vec3 root_pos = expected_roots[i];
      const glm::vec3 expected_pod = root_pos + glm::vec3{0.0f, 2.0f, 0.0f};
      const glm::vec3 expected_tip = root_pos + glm::vec3{0.0f, 2.0f, 3.0f};

      if (!IsMat4Finite(base_wt->world) || !IsMat4Finite(pod_wt->world) ||
          !IsMat4Finite(tip_wt->world) || !Vec3Near(glm::vec3(base_wt->world[3]), root_pos) ||
          !Vec3Near(glm::vec3(pod_wt->world[3]), expected_pod) ||
          !Vec3Near(glm::vec3(tip_wt->world[3]), expected_tip)) {
        all_positions_valid = false;
        break;
      }
    }

    CHECK(all_links_valid);
    CHECK(all_names_valid);
    CHECK(all_positions_valid);
  }

  TEST_CASE("World state round-trips 5,000 entities with FNV-1a integrity verification") {
    constexpr u32 kSnapshotEntityCount = 5000u;

    ecs::World src;
    std::unordered_map<std::string, ExpectedTransform> expected;
    expected.reserve(kSnapshotEntityCount);

    for (u32 i = 0u; i < kSnapshotEntityCount; ++i) {
      const ecs::Entity e = src.Create();
      auto &tr = src.Add<ecs::TransformComponent>(e);
      tr.position =
          glm::vec3{static_cast<f32>(i) * 0.5f - 1000.0f, static_cast<f32>(i % 50u) * 0.25f,
                    static_cast<f32>(i / 50u) * -1.75f};
      tr.rotation = glm::normalize(glm::angleAxis(glm::radians(static_cast<f32>(i % 360u)),
                                                  glm::normalize(glm::vec3{0.3f, 1.0f, 0.2f})));
      tr.scale =
          glm::vec3{1.0f + static_cast<f32>(i % 4u) * 0.25f, 1.0f + static_cast<f32>(i % 3u) * 0.5f,
                    1.0f + static_cast<f32>(i % 5u) * 0.1f};

      const std::string name = "SnapEnt_" + std::to_string(i);
      src.Add<ecs::NameComponent>(e).Set(name);
      expected.emplace(name, ExpectedTransform{tr.position, tr.rotation, tr.scale});
    }

    serialize::TypeRegistry reg;

    std::vector<u8> snapshot_bytes;
    serialize::SaveWorldToBlob(src, reg, snapshot_bytes);
    REQUIRE(!snapshot_bytes.empty());

    ecs::World dst;
    const auto restored = serialize::LoadWorldFromBlob(dst, reg, snapshot_bytes);
    REQUIRE(restored.has_value());
    CHECK(restored->entity_count == kSnapshotEntityCount);
    CHECK(dst.EntityCount() == kSnapshotEntityCount);

    u32 matched_count = 0u;
    bool all_transforms_exact = true;
    for (auto [e, tr, nc] : dst.View<const ecs::TransformComponent, const ecs::NameComponent>()) {
      (void)e;
      const auto it = expected.find(std::string(nc.Get()));
      if (it == expected.end()) {
        all_transforms_exact = false;
        break;
      }
      const ExpectedTransform &exp = it->second;
      if (!Vec3Near(tr.position, exp.position, 1e-5f) ||
          !QuatNear(tr.rotation, exp.rotation, 1e-5f) || !Vec3Near(tr.scale, exp.scale, 1e-5f) ||
          !IsVec3Finite(tr.position) || !IsVec3Finite(tr.scale)) {
        all_transforms_exact = false;
        break;
      }
      ++matched_count;
    }
    CHECK(all_transforms_exact);
    CHECK(matched_count == kSnapshotEntityCount);

    /* Flip a byte inside the payload and verify FNV-1a checksum rejects it. */
    std::vector<u8> corrupted = snapshot_bytes;
    corrupted[corrupted.size() / 2u] ^= 0x5Au;
    ecs::World bad_dst;
    CHECK_FALSE(serialize::LoadWorldFromBlob(bad_dst, reg, corrupted).has_value());
  }

  TEST_CASE("Async asset streaming handles 200 mixed-priority requests across "
            "4 worker threads with deduplication and cancellation") {
    constexpr u32 kUniqueActiveJobs = 140u;
    constexpr u32 kDuplicateRequests = 40u;
    constexpr u32 kCancelledDuplicateRequests = 10u;
    constexpr u32 kCancelledStandaloneRequests = 20u;
    constexpr u32 kTotalRequests =
        kUniqueActiveJobs + kDuplicateRequests + kCancelledStandaloneRequests;
    constexpr u32 kExpectedCompletedCallbacks =
        kUniqueActiveJobs + (kDuplicateRequests - kCancelledDuplicateRequests);
    constexpr u32 kExpectedCancelledRequests =
        kCancelledDuplicateRequests + kCancelledStandaloneRequests;
    constexpr u32 kFrameBudget = 16u;

    static_assert(kTotalRequests == 200u);

    assets::AsyncAssetLoader loader;
    const std::thread::id main_tid = std::this_thread::get_id();

    std::atomic<u32> loader_invocations{0u};
    std::atomic<u32> cancelled_loader_invocations{0u};
    u32 completed_callbacks = 0u;
    u32 cancelled_callbacks = 0u;
    bool all_callbacks_on_main_thread = true;
    bool all_payloads_valid = true;

    std::vector<assets::AsyncRequestId> active_ids;
    active_ids.reserve(kExpectedCompletedCallbacks);
    std::vector<assets::AsyncRequestId> cancel_ids;
    cancel_ids.reserve(kExpectedCancelledRequests);

    auto pick_priority = [](u32 idx) -> assets::LoadPriority {
      const u32 mod = idx % 3u;
      if (mod == 0u) {
        return assets::LoadPriority::Critical;
      }
      if (mod == 1u) {
        return assets::LoadPriority::Normal;
      }
      return assets::LoadPriority::Background;
    };

    /* Queue all 200 requests before starting workers so deduplication and
       cancellations execute deterministically under high fan-out. */
    for (u32 i = 0u; i < kUniqueActiveJobs; ++i) {
      const std::string path = "stress/asset_" + std::to_string(i) + ".bin";
      const u8 tag = static_cast<u8>((i & 0x7Fu) + 1u);
      const assets::AsyncRequestId req_id = loader.RequestBytes(
          path,
          [&loader_invocations, tag](std::string_view) -> Result<std::vector<u8>> {
            loader_invocations.fetch_add(1u, std::memory_order_relaxed);
            return std::vector<u8>{tag, static_cast<u8>(tag ^ 0x55u), 0xAAu};
          },
          [&, tag](std::string_view, Result<std::vector<u8>> res) {
            if (std::this_thread::get_id() != main_tid) {
              all_callbacks_on_main_thread = false;
            }
            if (!res.has_value() || res->size() != 3u || (*res)[0] != tag) {
              all_payloads_valid = false;
            }
            ++completed_callbacks;
          },
          pick_priority(i));
      REQUIRE(req_id != assets::kInvalidAsyncRequest);
      active_ids.push_back(req_id);
    }

    for (u32 i = 0u; i < kDuplicateRequests; ++i) {
      const std::string path = "stress/asset_" + std::to_string(i) + ".bin";
      const u8 tag = static_cast<u8>((i & 0x7Fu) + 1u);
      const bool will_cancel = (i >= (kDuplicateRequests - kCancelledDuplicateRequests));

      const assets::AsyncRequestId req_id = loader.RequestBytes(
          path,
          [&loader_invocations, tag](std::string_view) -> Result<std::vector<u8>> {
            loader_invocations.fetch_add(1u, std::memory_order_relaxed);
            return std::vector<u8>{tag, static_cast<u8>(tag ^ 0x55u), 0xAAu};
          },
          [&, tag, will_cancel](std::string_view, Result<std::vector<u8>> res) {
            if (std::this_thread::get_id() != main_tid) {
              all_callbacks_on_main_thread = false;
            }
            if (will_cancel) {
              ++cancelled_callbacks;
              return;
            }
            if (!res.has_value() || res->size() != 3u || (*res)[0] != tag) {
              all_payloads_valid = false;
            }
            ++completed_callbacks;
          },
          pick_priority(i + 1u));
      REQUIRE(req_id != assets::kInvalidAsyncRequest);
      if (will_cancel) {
        cancel_ids.push_back(req_id);
      } else {
        active_ids.push_back(req_id);
      }
    }

    for (u32 i = 0u; i < kCancelledStandaloneRequests; ++i) {
      const std::string path = "stress/cancel_" + std::to_string(i) + ".bin";
      const assets::AsyncRequestId req_id = loader.RequestBytes(
          path,
          [&cancelled_loader_invocations](std::string_view) -> Result<std::vector<u8>> {
            cancelled_loader_invocations.fetch_add(1u, std::memory_order_relaxed);
            return std::vector<u8>{0xFFu};
          },
          [&](std::string_view, Result<std::vector<u8>>) { ++cancelled_callbacks; },
          pick_priority(i + 2u));
      REQUIRE(req_id != assets::kInvalidAsyncRequest);
      cancel_ids.push_back(req_id);
    }

    REQUIRE(cancel_ids.size() == kExpectedCancelledRequests);
    for (const assets::AsyncRequestId id : cancel_ids) {
      CHECK(loader.Cancel(id));
      CHECK(loader.Status(id) == assets::LoadStatus::Cancelled);
    }

    loader.Initialize(4u);

    u32 total_jobs_drained = 0u;
    u32 poll_iterations = 0u;
    bool budget_respected = true;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);

    while (std::chrono::steady_clock::now() < deadline) {
      const u32 drained = loader.PollCompletions(kFrameBudget);
      if (drained > kFrameBudget) {
        budget_respected = false;
      }
      total_jobs_drained += drained;
      if (drained > 0u) {
        ++poll_iterations;
      }

      const assets::AsyncLoaderStats s = loader.Stats();
      if (s.in_flight == 0u && s.ready_queue == 0u && total_jobs_drained >= kUniqueActiveJobs) {
        break;
      }
      if (drained == 0u) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    }

    const assets::AsyncLoaderStats final_stats = loader.Stats();
    CHECK(budget_respected);
    CHECK(poll_iterations >= (kUniqueActiveJobs / kFrameBudget));
    CHECK(total_jobs_drained == kUniqueActiveJobs);
    CHECK(loader_invocations.load() == kUniqueActiveJobs);
    CHECK(cancelled_loader_invocations.load() == 0u);
    CHECK(completed_callbacks == kExpectedCompletedCallbacks);
    CHECK(cancelled_callbacks == 0u);
    CHECK(all_callbacks_on_main_thread);
    CHECK(all_payloads_valid);

    CHECK(final_stats.submitted == kTotalRequests);
    CHECK(final_stats.completed == kExpectedCompletedCallbacks);
    CHECK(final_stats.failed == 0u);
    CHECK(final_stats.cancelled == kExpectedCancelledRequests);
    CHECK(final_stats.in_flight == 0u);
    CHECK(final_stats.ready_queue == 0u);

    bool all_active_ready = true;
    for (const assets::AsyncRequestId id : active_ids) {
      if (loader.Status(id) != assets::LoadStatus::Ready) {
        all_active_ready = false;
        break;
      }
    }
    CHECK(all_active_ready);

    loader.Shutdown();
  }

} /* TEST_SUITE("EngineLimits") */
