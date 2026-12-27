#include <doctest.h>

#include <bit>
#include <cmath>
#include <vector>

#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/gfx_3d/depth_convention.hpp>
#include <mosaic/gfx_3d/ecs_render_sync.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/serialize/world_serializer.hpp>

namespace {

using namespace mosaic;
using namespace mosaic::gfx_3d;

bool Vec3Near(const glm::vec3 &a, const glm::vec3 &b, f32 eps = 1e-4f) {
  return std::abs(a.x - b.x) <= eps && std::abs(a.y - b.y) <= eps && std::abs(a.z - b.z) <= eps;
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

} /* namespace */

TEST_SUITE("EcsRenderSync") {

  TEST_CASE("Mesh and material handles survive binary and JSON serialization") {
    serialize::TypeRegistry registry;
    REQUIRE(registry.Register<ecs::RenderMeshRefComponent>("test.render_mesh", "Render Mesh",
                                                           "Rendering"));
    ecs::World world;
    const ecs::Entity source = world.Create();
    world.Add<ecs::RenderMeshRefComponent>(
        source, ecs::RenderMeshRefComponent{.mesh = {3u, 7u}, .material = {2u, 9u}});

    std::vector<u8> blob;
    serialize::SaveWorldToBlob(world, registry, blob);
    ecs::World loaded;
    REQUIRE(serialize::LoadWorldFromBlob(loaded, registry, blob).has_value());
    u32 found = 0u;
    for (auto [entity, ref] : loaded.View<const ecs::RenderMeshRefComponent>()) {
      (void)entity;
      ++found;
      CHECK(ref.mesh == MeshHandle{3u, 7u});
      CHECK(ref.material == MaterialHandle{2u, 9u});
    }
    CHECK(found == 1u);

    const serialize::ComponentTypeDesc *desc = registry.Find("test.render_mesh");
    REQUIRE(desc != nullptr);
    REQUIRE(static_cast<bool>(desc->write_json));
    const auto json = desc->write_json(world, source);
    REQUIRE(json.has_value());
    const ecs::Entity target = world.Create();
    REQUIRE(registry.ReadComponent(world, target, "test.render_mesh", json->View()).has_value());
    CHECK(world.Get<ecs::RenderMeshRefComponent>(target).mesh == MeshHandle{3u, 7u});
    CHECK(world.Get<ecs::RenderMeshRefComponent>(target).material == MaterialHandle{2u, 9u});
  }

  TEST_CASE("SubmitRenderables filters invalid entries and resolves transforms") {
    ecs::World world;
    GpuScene scene;

    /* Valid entity with WorldTransformComponent (should override Transform). */
    const ecs::Entity e_world = world.Create();
    auto &ref_world = world.Add<ecs::RenderMeshRefComponent>(e_world);
    ref_world.mesh = {3u, 1u};
    ref_world.material = {7u, 1u};
    ref_world.visible = true;
    ref_world.casts_shadow = true;
    ref_world.layer_mask = 0x0Fu;

    auto &tr_ignored = world.Add<ecs::TransformComponent>(e_world);
    tr_ignored.position = glm::vec3{1.0f, 2.0f, 3.0f};
    auto &wt = world.Add<ecs::WorldTransformComponent>(e_world);
    wt.world = glm::translate(glm::mat4{1.0f}, glm::vec3{10.0f, 20.0f, 30.0f});

    /* Valid entity with only TransformComponent (fallback to TRS). */
    const ecs::Entity e_local = world.Create();
    auto &ref_local = world.Add<ecs::RenderMeshRefComponent>(e_local);
    ref_local.mesh = {4u, 1u};
    ref_local.material = {8u, 1u};
    ref_local.visible = true;
    ref_local.casts_shadow = false;
    ref_local.layer_mask = 0xF0u;

    auto &tr_local = world.Add<ecs::TransformComponent>(e_local);
    tr_local.position = glm::vec3{-5.0f, 2.0f, 6.0f};
    tr_local.scale = glm::vec3{2.0f, 3.0f, 4.0f};

    /* Invisible entity: must be skipped. */
    const ecs::Entity e_hidden = world.Create();
    auto &ref_hidden = world.Add<ecs::RenderMeshRefComponent>(e_hidden);
    ref_hidden.mesh = {5u, 1u};
    ref_hidden.material = {9u, 1u};
    ref_hidden.visible = false;

    /* Zero mesh handle entity: must be skipped. */
    const ecs::Entity e_no_mesh = world.Create();
    auto &ref_no_mesh = world.Add<ecs::RenderMeshRefComponent>(e_no_mesh);
    ref_no_mesh.mesh = {};
    ref_no_mesh.material = {9u, 1u};
    ref_no_mesh.visible = true;

    /* Zero material handle entity: must be skipped. */
    const ecs::Entity e_no_mat = world.Create();
    auto &ref_no_mat = world.Add<ecs::RenderMeshRefComponent>(e_no_mat);
    ref_no_mat.mesh = {5u, 1u};
    ref_no_mat.material = {};
    ref_no_mat.visible = true;

    const u32 count = EcsRenderSync::SubmitRenderables(world, scene, true);
    CHECK(count == 2u);
    REQUIRE(scene.Queue().size() == 2u);

    bool saw_world = false;
    bool saw_local = false;
    for (const RenderObject &obj : scene.Queue()) {
      if (obj.mesh.index == 3u) {
        saw_world = true;
        CHECK(obj.material.index == 7u);
        CHECK(obj.casts_shadow == true);
        CHECK(obj.layer_mask == 0x0Fu);
        CHECK(Vec3Near(glm::vec3(obj.model[3]), glm::vec3{10.0f, 20.0f, 30.0f}));
      } else if (obj.mesh.index == 4u) {
        saw_local = true;
        CHECK(obj.material.index == 8u);
        CHECK(obj.casts_shadow == false);
        CHECK(obj.layer_mask == 0xF0u);
        CHECK(Vec3Near(glm::vec3(obj.model[3]), glm::vec3{-5.0f, 2.0f, 6.0f}));
        CHECK(doctest::Approx(glm::length(glm::vec3(obj.model[0]))).epsilon(1e-4f) == 2.0f);
        CHECK(doctest::Approx(glm::length(glm::vec3(obj.model[1]))).epsilon(1e-4f) == 3.0f);
        CHECK(doctest::Approx(glm::length(glm::vec3(obj.model[2]))).epsilon(1e-4f) == 4.0f);
      }
    }
    CHECK(saw_world);
    CHECK(saw_local);
  }

  TEST_CASE("ExtractLights extracts point and spot lights and skips disabled "
            "and directional lights") {
    ecs::World world;

    /* Enabled point light with WorldTransformComponent. */
    const ecs::Entity e_point = world.Create();
    auto &pt = world.Add<ecs::LightComponent>(e_point);
    pt.type = rhi::LightType::POINT;
    pt.color = glm::vec3{1.0f, 0.5f, 0.25f};
    pt.intensity = 4.5f;
    pt.range = 18.0f;
    pt.enabled = true;
    auto &pt_wt = world.Add<ecs::WorldTransformComponent>(e_point);
    pt_wt.world = glm::translate(glm::mat4{1.0f}, glm::vec3{3.0f, 4.0f, 5.0f});

    /* Enabled spot light rotated -90 deg around X so -Z points down (0, -1, 0). */
    const ecs::Entity e_spot = world.Create();
    auto &sp = world.Add<ecs::LightComponent>(e_spot);
    sp.type = rhi::LightType::SPOT;
    sp.color = glm::vec3{0.2f, 0.8f, 1.0f};
    sp.intensity = 12.0f;
    sp.range = 25.0f;
    sp.inner_cone_angle = glm::radians(15.0f);
    sp.outer_cone_angle = glm::radians(30.0f);
    sp.enabled = true;
    auto &sp_tr = world.Add<ecs::TransformComponent>(e_spot);
    sp_tr.position = glm::vec3{0.0f, 10.0f, -2.0f};
    sp_tr.rotation = glm::angleAxis(glm::radians(-90.0f), glm::vec3{1.0f, 0.0f, 0.0f});

    /* Disabled point light: must be skipped. */
    const ecs::Entity e_disabled = world.Create();
    auto &dis = world.Add<ecs::LightComponent>(e_disabled);
    dis.type = rhi::LightType::POINT;
    dis.enabled = false;
    dis.intensity = 5.0f;
    dis.range = 10.0f;

    /* Directional light: must be skipped by ExtractLights. */
    const ecs::Entity e_dir = world.Create();
    auto &dir = world.Add<ecs::LightComponent>(e_dir);
    dir.type = rhi::LightType::DIRECTIONAL;
    dir.enabled = true;
    dir.intensity = 3.0f;
    dir.range = 100.0f;

    std::vector<GpuLight> lights;
    const u32 extracted = EcsRenderSync::ExtractLights(world, lights, true);
    CHECK(extracted == 2u);
    REQUIRE(lights.size() == 2u);

    bool saw_point = false;
    bool saw_spot = false;
    for (const GpuLight &l : lights) {
      if (l.params.x == kLightTypePoint) {
        saw_point = true;
        CHECK(Vec3Near(glm::vec3(l.pos_range), glm::vec3{3.0f, 4.0f, 5.0f}));
        CHECK(doctest::Approx(l.pos_range.w).epsilon(1e-4f) == 18.0f);
        CHECK(Vec3Near(glm::vec3(l.color_intensity), glm::vec3{1.0f, 0.5f, 0.25f}));
        CHECK(doctest::Approx(l.color_intensity.w).epsilon(1e-4f) == 4.5f);
        CHECK((l.params.z & kLightFlagEnabled) != 0u);
      } else if (l.params.x == kLightTypeSpot) {
        saw_spot = true;
        CHECK(Vec3Near(glm::vec3(l.pos_range), glm::vec3{0.0f, 10.0f, -2.0f}));
        CHECK(doctest::Approx(l.pos_range.w).epsilon(1e-4f) == 25.0f);
        CHECK(Vec3Near(glm::vec3(l.dir_cos_outer), glm::vec3{0.0f, -1.0f, 0.0f}));
        CHECK(doctest::Approx(l.dir_cos_outer.w).epsilon(1e-4f) == std::cos(glm::radians(30.0f)));
        const f32 cos_inner = std::bit_cast<f32>(l.params.y);
        CHECK(doctest::Approx(cos_inner).epsilon(1e-4f) == std::cos(glm::radians(15.0f)));
        CHECK((l.params.z & kLightFlagEnabled) != 0u);
      }
    }
    CHECK(saw_point);
    CHECK(saw_spot);
  }

  TEST_CASE("ExtractDirectionalSun updates DirectionalSunDesc") {
    ecs::World world;
    DirectionalSunDesc atmo{};

    CHECK_FALSE(EcsRenderSync::ExtractDirectionalSun(world, atmo));

    const ecs::Entity e_sun = world.Create();
    auto &sun = world.Add<ecs::LightComponent>(e_sun);
    sun.type = rhi::LightType::DIRECTIONAL;
    sun.color = glm::vec3{1.0f, 0.9f, 0.75f};
    sun.intensity = 6.2f;
    sun.enabled = true;

    /* Rotate -90 deg around X so forward (-Z) points down and +Z points up. */
    auto &sun_tr = world.Add<ecs::TransformComponent>(e_sun);
    sun_tr.rotation = glm::angleAxis(glm::radians(-90.0f), glm::vec3{1.0f, 0.0f, 0.0f});

    CHECK(EcsRenderSync::ExtractDirectionalSun(world, atmo));
    CHECK(Vec3Near(atmo.direction, glm::vec3{0.0f, 1.0f, 0.0f}));
    CHECK(Vec3Near(atmo.color, glm::vec3{1.0f, 0.9f, 0.75f}));
    CHECK(doctest::Approx(atmo.intensity).epsilon(1e-4f) == 6.2f);
  }

  TEST_CASE("ExtractActiveCamera builds Reverse-Z RenderCameraDesc from "
            "CameraComponent and WorldTransformComponent") {
    ecs::World world;
    RenderCameraDesc out_cam{};

    CHECK_FALSE(EcsRenderSync::ExtractActiveCamera(world, 16.0f / 9.0f, out_cam));

    /* Lower-priority active camera. */
    const ecs::Entity e_low = world.Create();
    auto &cam_low = world.Add<ecs::CameraComponent>(e_low);
    cam_low.active = true;
    cam_low.priority = 1;
    cam_low.fov = glm::radians(45.0f);

    /* Higher-priority active camera with WorldTransformComponent. */
    const ecs::Entity e_main = world.Create();
    auto &cam_main = world.Add<ecs::CameraComponent>(e_main);
    cam_main.active = true;
    cam_main.priority = 10;
    cam_main.fov = glm::radians(60.0f);
    cam_main.near_plane = 0.25f;
    cam_main.far_plane = 500.0f;

    auto &cam_wt = world.Add<ecs::WorldTransformComponent>(e_main);
    cam_wt.world = glm::translate(glm::mat4{1.0f}, glm::vec3{2.0f, 5.0f, 12.0f});

    /* Inactive higher-priority camera: must be ignored. */
    const ecs::Entity e_inactive = world.Create();
    auto &cam_inactive = world.Add<ecs::CameraComponent>(e_inactive);
    cam_inactive.active = false;
    cam_inactive.priority = 99;

    const f32 aspect = 16.0f / 9.0f;
    CHECK(EcsRenderSync::ExtractActiveCamera(world, aspect, out_cam));
    CHECK(Vec3Near(out_cam.position, glm::vec3{2.0f, 5.0f, 12.0f}));
    CHECK(Mat4Near(out_cam.view, glm::inverse(cam_wt.world)));
    CHECK(Mat4Near(out_cam.proj, ReverseZPerspective(glm::radians(60.0f), aspect, 0.25f, 500.0f)));
    CHECK(doctest::Approx(out_cam.fovy_rad).epsilon(1e-5f) == glm::radians(60.0f));
    CHECK(doctest::Approx(out_cam.near_z).epsilon(1e-5f) == 0.25f);
    CHECK(doctest::Approx(out_cam.far_z).epsilon(1e-5f) == 500.0f);
  }

  TEST_CASE("SyncFrame integrates renderables, lights, sun, and camera") {
    ecs::World world;
    GpuScene scene;
    std::vector<GpuLight> lights;
    EcsFrameInputs frame{};

    const ecs::Entity e_mesh = world.Create();
    auto &ref = world.Add<ecs::RenderMeshRefComponent>(e_mesh);
    ref.mesh = {1u, 1u};
    ref.material = {2u, 1u};
    auto &mesh_wt = world.Add<ecs::WorldTransformComponent>(e_mesh);
    mesh_wt.world = glm::translate(glm::mat4{1.0f}, glm::vec3{1.0f, 0.0f, 0.0f});

    const ecs::Entity e_pt = world.Create();
    auto &pt = world.Add<ecs::LightComponent>(e_pt);
    pt.type = rhi::LightType::POINT;
    pt.range = 12.0f;
    pt.intensity = 2.0f;
    auto &pt_wt = world.Add<ecs::WorldTransformComponent>(e_pt);
    pt_wt.world = glm::translate(glm::mat4{1.0f}, glm::vec3{0.0f, 3.0f, 0.0f});

    const ecs::Entity e_sun = world.Create();
    auto &sun = world.Add<ecs::LightComponent>(e_sun);
    sun.type = rhi::LightType::DIRECTIONAL;
    sun.color = glm::vec3{1.0f, 0.98f, 0.9f};
    sun.intensity = 4.0f;

    const ecs::Entity e_cam = world.Create();
    auto &cam = world.Add<ecs::CameraComponent>(e_cam);
    cam.active = true;
    cam.fov = glm::radians(65.0f);
    cam.near_plane = 0.1f;
    cam.far_plane = 300.0f;
    auto &cam_wt = world.Add<ecs::WorldTransformComponent>(e_cam);
    cam_wt.world = glm::translate(glm::mat4{1.0f}, glm::vec3{0.0f, 2.0f, 8.0f});

    const EcsSyncStats stats = EcsRenderSync::SyncFrame(world, scene, lights, 16.0f / 9.0f, frame);

    CHECK(stats.renderables_submitted == 1u);
    CHECK(stats.lights_extracted == 1u);
    CHECK(stats.camera_found == true);
    CHECK(scene.Queue().size() == 1u);
    CHECK(lights.size() == 1u);
    CHECK(frame.lights.size() == 1u);
    CHECK(frame.lights.data() == lights.data());
    CHECK(Vec3Near(frame.sun.color, glm::vec3{1.0f, 0.98f, 0.9f}));
    CHECK(doctest::Approx(frame.sun.intensity).epsilon(1e-4f) == 4.0f);
    CHECK(Vec3Near(frame.camera.position, glm::vec3{0.0f, 2.0f, 8.0f}));
  }

  TEST_CASE("CameraComponent yaw and pitch are radians measured from -Z") {
    constexpr f32 kHalfPi = 1.57079633f;
    ecs::CameraComponent cam;
    CHECK(Vec3Near(cam.GetForward(), {0.0f, 0.0f, -1.0f}));
    CHECK(Vec3Near(cam.GetRight(), {1.0f, 0.0f, 0.0f}));
    cam.yaw = kHalfPi; /* positive yaw turns left */
    CHECK(Vec3Near(cam.GetForward(), {-1.0f, 0.0f, 0.0f}));
    cam.yaw = 0.0f;
    cam.pitch = kHalfPi * 0.5f;
    CHECK(Vec3Near(cam.GetForward(), {0.0f, 0.70710678f, -0.70710678f}));
  }

} /* TEST_SUITE("EcsRenderSync") */
