#include <doctest.h>

#include <cmath>

#include <mosaic/gfx_3d/debug_draw.hpp>
#include <mosaic/gfx_3d/depth_convention.hpp>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <vector>

#include <mosaic/ecs/components_core.hpp>
#include <mosaic/gfx_3d/gpu_cull_pass.hpp>
#include <mosaic/gfx_3d/entity_picking.hpp>
#include <mosaic/gfx/hud_renderer.hpp>
#include <mosaic/gfx_3d/render_passes.hpp>
#include <mosaic/gfx_3d/gpu_scene.hpp>
#include <mosaic/gfx/staging_uploader.hpp>
#include <mosaic/gfx/texture_utils.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/rhi/rhi_device.hpp>

#include "test_stub_shaders.hpp"

namespace {

bool MatrixIsFinite(const glm::mat4 &m) {
  for (int c = 0; c < 4; ++c) {
    for (int r = 0; r < 4; ++r) {
      if (!std::isfinite(m[c][r])) {
        return false;
      }
    }
  }
  return true;
}

} /* namespace */

TEST_SUITE("GpuScene") {

  TEST_CASE("ScreenPointToRay unprojects center, top, and right pixels under "
            "ReverseZPerspective") {
    constexpr f32 kViewportW = 1280.0f;
    constexpr f32 kViewportH = 720.0f;
    constexpr f32 kNear = 0.1f;
    constexpr f32 kFar = 1000.0f;

    const glm::mat4 view = glm::lookAt(glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f),
                                       glm::vec3(0.0f, 1.0f, 0.0f));
    const glm::mat4 proj = mosaic::gfx_3d::ReverseZPerspective(
        glm::radians(60.0f), kViewportW / kViewportH, kNear, kFar);
    const glm::mat4 inv_vp = glm::inverse(proj * view);

    /* Center pixel unprojects straight down camera -Z. */
    const mosaic::gfx_3d::Ray center_ray = mosaic::gfx_3d::ScreenPointToRay(
        kViewportW * 0.5f, kViewportH * 0.5f, kViewportW, kViewportH, inv_vp);
    CHECK(center_ray.origin.x == doctest::Approx(0.0f).epsilon(1e-4f));
    CHECK(center_ray.origin.y == doctest::Approx(0.0f).epsilon(1e-4f));
    CHECK(center_ray.origin.z == doctest::Approx(-kNear).epsilon(1e-4f));
    CHECK(center_ray.direction.x == doctest::Approx(0.0f).epsilon(1e-4f));
    CHECK(center_ray.direction.y == doctest::Approx(0.0f).epsilon(1e-4f));
    CHECK(center_ray.direction.z == doctest::Approx(-1.0f).epsilon(1e-4f));

    /* Top-of-screen pixel (y = 0) points upward (+Y) and forward (-Z). */
    const mosaic::gfx_3d::Ray top_ray =
        mosaic::gfx_3d::ScreenPointToRay(kViewportW * 0.5f, 0.0f, kViewportW, kViewportH, inv_vp);
    CHECK(top_ray.direction.x == doctest::Approx(0.0f).epsilon(1e-4f));
    CHECK(top_ray.direction.y > 0.0f);
    CHECK(top_ray.direction.z < 0.0f);

    /* Right-of-screen pixel (x = viewport_w) points right (+X) and forward (-Z).
     */
    const mosaic::gfx_3d::Ray right_ray = mosaic::gfx_3d::ScreenPointToRay(
        kViewportW, kViewportH * 0.5f, kViewportW, kViewportH, inv_vp);
    CHECK(right_ray.direction.x > 0.0f);
    CHECK(right_ray.direction.y == doctest::Approx(0.0f).epsilon(1e-4f));
    CHECK(right_ray.direction.z < 0.0f);
  }

  TEST_CASE("ComputeCascadeMatrices produces 4 finite matrices with "
            "monotonically increasing split depths") {
    const glm::mat4 view = glm::lookAt(glm::vec3(0.0f, 3.0f, 10.0f), glm::vec3(0.0f, 0.0f, 0.0f),
                                       glm::vec3(0.0f, 1.0f, 0.0f));
    const glm::vec3 light_dir = glm::normalize(glm::vec3(0.5f, 1.0f, 0.4f));

    const auto cascades = mosaic::gfx_3d::ComputeCascadeMatrices(
        view, glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 150.0f, light_dir);

    f32 prev_split = 0.0f;
    for (u32 i = 0; i < 4u; ++i) {
      CHECK(MatrixIsFinite(cascades.light_vp[i]));
      CHECK(std::isfinite(cascades.split_depths[i]));
      CHECK(cascades.split_depths[i] > prev_split);
      prev_split = cascades.split_depths[i];
    }
  }

  TEST_CASE("DebugDraw records lines, rays, AABBs, boxes, spheres, axes, and "
            "clears cleanly") {
    mosaic::gfx_3d::DebugDraw dd;
    CHECK(dd.LineCount() == 0u);
    CHECK(dd.Vertices().empty());

    const glm::vec4 white{1.0f, 1.0f, 1.0f, 1.0f};
    dd.AddLine({0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, white);
    const u32 after_line = dd.LineCount();
    CHECK(after_line == 1u);
    CHECK(dd.Vertices().size() == 2u);

    dd.AddRay({0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, 10.0f, white);
    const u32 after_ray = dd.LineCount();
    CHECK(after_ray > after_line);

    dd.AddAabb({-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, 1.0f}, white);
    const u32 after_aabb = dd.LineCount();
    CHECK(after_aabb >= after_ray + 12u);

    dd.AddBox(glm::mat4(1.0f), {0.5f, 0.5f, 0.5f}, white);
    const u32 after_box = dd.LineCount();
    CHECK(after_box >= after_aabb + 12u);

    dd.AddSphere({2.0f, 1.0f, 0.0f}, 1.0f, white);
    const u32 after_sphere = dd.LineCount();
    CHECK(after_sphere > after_box);

    dd.AddAxes(glm::mat4(1.0f), 1.0f);
    const u32 after_axes = dd.LineCount();
    CHECK(after_axes >= after_sphere + 3u);
    CHECK(dd.Vertices().size() == static_cast<size_t>(after_axes) * 2u);

    dd.Clear();
    CHECK(dd.LineCount() == 0u);
    CHECK(dd.Vertices().empty());
  }

  TEST_CASE("HudRenderer records rects, outlines, crosshairs, text, and clears "
            "cleanly") {
    mosaic::gfx::HudRenderer hud;
    CHECK(hud.QuadCount() == 0u);
    CHECK(hud.Vertices().empty());

    const glm::vec4 white{1.0f, 1.0f, 1.0f, 1.0f};
    hud.DrawRect(10.0f, 10.0f, 100.0f, 40.0f, white);
    const u32 after_rect = hud.QuadCount();
    CHECK(after_rect == 1u);
    CHECK(hud.Vertices().size() == 6u);

    hud.DrawRectOutline(10.0f, 10.0f, 100.0f, 40.0f, 2.0f, white);
    const u32 after_outline = hud.QuadCount();
    CHECK(after_outline == after_rect + 4u);

    hud.DrawCrosshair(640.0f, 360.0f, 12.0f, 4.0f, 2.0f, white);
    const u32 after_cross = hud.QuadCount();
    CHECK(after_cross > after_outline);

    hud.DrawText(20.0f, 20.0f, 2.0f, "MOSAIC FPS", white);
    const u32 after_text = hud.QuadCount();
    CHECK(after_text > after_cross);
    CHECK(hud.Vertices().size() == static_cast<size_t>(after_text) * 6u);

    hud.Clear();
    CHECK(hud.QuadCount() == 0u);
    CHECK(hud.Vertices().empty());
  }

  TEST_CASE("RenderObject defaults layer_mask to all layers") {
    const mosaic::gfx_3d::RenderObject obj{};
    CHECK(obj.layer_mask == 0xFFFFFFFFu);
    CHECK(obj.casts_shadow);
    CHECK_FALSE(obj.mesh.IsValid());
    CHECK_FALSE(obj.material.IsValid());
  }

  TEST_CASE("GpuScene UpdateMaterial replaces material entries in place") {
    mosaic::gfx_3d::GpuScene renderer;

    mosaic::gfx_3d::GpuMaterial initial{};
    initial.base_color = {0.2f, 0.4f, 0.6f, 1.0f};
    initial.metallic = 0.1f;
    initial.roughness = 0.7f;
    initial.uv_scale = 2.0f;

    CHECK_FALSE(renderer.UpdateMaterial({}, initial).has_value());
    CHECK_FALSE(renderer.UpdateMaterial({0u, 1u}, initial).has_value());

    const auto id_res = renderer.CreateMaterial(initial);
    REQUIRE(id_res.has_value());
    const mosaic::gfx_3d::MaterialHandle mat_id = *id_res;
    CHECK(mat_id.index == 0u);
    CHECK(mat_id.IsValid());

    const mosaic::gfx_3d::GpuMaterial *before = renderer.GetMaterial(mat_id);
    REQUIRE(before != nullptr);
    CHECK(before->roughness == doctest::Approx(0.7f));
    CHECK(before->uv_scale == doctest::Approx(2.0f));

    mosaic::gfx_3d::GpuMaterial updated{};
    updated.base_color = {0.9f, 0.3f, 0.1f, 1.0f};
    updated.metallic = 0.85f;
    updated.roughness = 0.25f;
    updated.emissive_strength = 0.5f;
    updated.uv_scale = 8.0f;
    updated.receive_shadows = false;
    updated.apply_fog = false;

    REQUIRE(renderer.UpdateMaterial(mat_id, updated).has_value());

    const mosaic::gfx_3d::GpuMaterial *after = renderer.GetMaterial(mat_id);
    REQUIRE(after != nullptr);
    CHECK(after->base_color.r == doctest::Approx(0.9f));
    CHECK(after->base_color.g == doctest::Approx(0.3f));
    CHECK(after->base_color.b == doctest::Approx(0.1f));
    CHECK(after->metallic == doctest::Approx(0.85f));
    CHECK(after->roughness == doctest::Approx(0.25f));
    CHECK(after->emissive_strength == doctest::Approx(0.5f));
    CHECK(after->uv_scale == doctest::Approx(8.0f));
    CHECK_FALSE(after->receive_shadows);
    CHECK_FALSE(after->apply_fog);
    CHECK_FALSE(renderer.UpdateMaterial({mat_id.index + 1u, mat_id.version}, updated).has_value());
  }

  TEST_CASE("GpuScene RegisterExternalMesh tracks non-owned GPU buffers") {
    mosaic::gfx_3d::GpuScene renderer;

    /* Reject invalid/incomplete external mesh descriptors. */
    mosaic::gfx_3d::GpuMesh invalid{};
    CHECK_FALSE(renderer.RegisterExternalMesh(invalid).has_value());

    mosaic::gfx_3d::GpuMesh zero_verts{};
    zero_verts.vertex_buffer = mosaic::rhi::BufferHandle::FromBits(0x101u);
    zero_verts.index_buffer = mosaic::rhi::BufferHandle::FromBits(0x202u);
    zero_verts.vertex_count = 0u;
    zero_verts.index_count = 36u;
    CHECK_FALSE(renderer.RegisterExternalMesh(zero_verts).has_value());

    mosaic::gfx_3d::GpuMesh external{};
    external.vertex_buffer = mosaic::rhi::BufferHandle::FromBits(0x101u);
    external.index_buffer = mosaic::rhi::BufferHandle::FromBits(0x202u);
    external.vertex_count = 24u;
    external.index_count = 36u;
    external.aabb_min = {-0.5f, -0.5f, -0.5f};
    external.aabb_max = {0.5f, 0.5f, 0.5f};
    external.owns_buffers = true;
    external.in_mega_buffer = true;

    const auto mesh_id_res = renderer.RegisterExternalMesh(external);
    REQUIRE(mesh_id_res.has_value());
    const mosaic::gfx_3d::MeshHandle mesh_id = *mesh_id_res;
    CHECK(mesh_id.index == 0u);
    CHECK(mesh_id.IsValid());

    const mosaic::gfx_3d::GpuMesh *stored = renderer.GetMesh(mesh_id);
    REQUIRE(stored != nullptr);
    CHECK(stored->vertex_buffer == external.vertex_buffer);
    CHECK(stored->index_buffer == external.index_buffer);
    CHECK(stored->vertex_count == 24u);
    CHECK(stored->index_count == 36u);
    CHECK_FALSE(stored->owns_buffers);
    CHECK_FALSE(stored->in_mega_buffer);
  }

  TEST_CASE("RhiDevice BeginTimestamp EndTimestamp and GetLastGpuTimings "
            "complete cleanly on NullBackend") {
    auto dev_res = mosaic::rhi::RhiDevice::Create({.presentation_window = {}, .validation = false});
    if (!dev_res) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
      REQUIRE_MESSAGE(dev_res.has_value(),
                      "Null RHI RhiDevice::Create failed: ", dev_res.error().message);
#else
      MESSAGE("Skipping headless RHI timestamp test (no backend device "
              "available): ",
              dev_res.error().message);
      return;
#endif
    }

    auto &rhi = **dev_res;

    /* Also verify DestroyAll leaves externally registered RHI buffers alive. */
    auto vb_res = rhi.CreateBuffer({
        .size = sizeof(mosaic::assets::MeshVertex) * 3u,
        .usage = mosaic::rhi::BufferUsage::Vertex,
        .memory = mosaic::rhi::MemoryAccess::Upload,
    });
    auto ib_res = rhi.CreateBuffer({
        .size = sizeof(u32) * 3u,
        .usage = mosaic::rhi::BufferUsage::Index,
        .memory = mosaic::rhi::MemoryAccess::Upload,
    });
    REQUIRE(vb_res.has_value());
    REQUIRE(ib_res.has_value());

    mosaic::gfx_3d::GpuScene renderer;
    mosaic::gfx_3d::GpuMesh ext{};
    ext.vertex_buffer = *vb_res;
    ext.index_buffer = *ib_res;
    ext.vertex_count = 3u;
    ext.index_count = 3u;
    const auto ext_id = renderer.RegisterExternalMesh(ext);
    REQUIRE(ext_id.has_value());
    renderer.DestroyAll(rhi);

    auto enc_res = rhi.BeginCommands(mosaic::rhi::QueueType::Graphics);
    REQUIRE(enc_res.has_value());
    auto enc = std::move(*enc_res);

    REQUIRE(enc.BeginTimestamp("Skin").has_value());
    REQUIRE(enc.EndTimestamp().has_value());
    REQUIRE(enc.BeginTimestamp("Shadow").has_value());
    REQUIRE(enc.EndTimestamp().has_value());
    REQUIRE(enc.BeginTimestamp("PBR").has_value());
    REQUIRE(enc.EndTimestamp().has_value());
    REQUIRE(enc.BeginTimestamp("Sky").has_value());
    REQUIRE(enc.EndTimestamp().has_value());

    auto pt_res = rhi.Submit(std::move(enc));
    REQUIRE(pt_res.has_value());
    auto wait_res = rhi.Wait(*pt_res);
    REQUIRE(wait_res.has_value());
    CHECK(*wait_res);
    REQUIRE(rhi.CollectGarbage().has_value());

    const auto timings = rhi.GetLastGpuTimings();
    CHECK(timings.size() <= mosaic::rhi::kMaxGpuPassTimings);
    for (const auto &t : timings) {
      CHECK(std::isfinite(t.gpu_ms));
      CHECK(t.gpu_ms >= 0.0);
    }

    /* External buffers remain caller-owned and destroy cleanly. */
    REQUIRE(rhi.Destroy(*vb_res).has_value());
    REQUIRE(rhi.Destroy(*ib_res).has_value());
  }

  TEST_CASE("GpuScene DestroyMesh and DestroyMaterial reuse freed slots") {
    auto dev_res = mosaic::rhi::RhiDevice::Create({.presentation_window = {}, .validation = false});
    if (!dev_res) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
      REQUIRE_MESSAGE(dev_res.has_value(),
                      "Null RHI RhiDevice::Create failed: ", dev_res.error().message);
#else
      MESSAGE("Skipping: no RHI device: ", dev_res.error().message);
      return;
#endif
    }
    auto &rhi = **dev_res;

    mosaic::gfx_3d::GpuScene renderer;

    mosaic::assets::LoadedMesh tri_mesh{};
    tri_mesh.vertices = {
        {.px = 0.0f, .py = 0.0f, .pz = 0.0f, .ny = 1.0f},
        {.px = 1.0f, .py = 0.0f, .pz = 0.0f, .ny = 1.0f},
        {.px = 0.0f, .py = 0.0f, .pz = 1.0f, .ny = 1.0f},
    };
    tri_mesh.indices = {0u, 1u, 2u};

    auto m0 = renderer.UploadMesh(rhi, tri_mesh);
    auto m1 = renderer.UploadMesh(rhi, tri_mesh);
    auto m2 = renderer.UploadMesh(rhi, tri_mesh);
    REQUIRE(m0.has_value());
    REQUIRE(m1.has_value());
    REQUIRE(m2.has_value());
    CHECK(m0->index == 0u);
    CHECK(m1->index == 1u);
    CHECK(m2->index == 2u);

    /* Destroy middle mesh slot and verify it becomes null and is reused. */
    REQUIRE(renderer.DestroyMesh(rhi, *m1).has_value());
    CHECK(renderer.GetMesh(*m1) == nullptr);
    CHECK(renderer.GetMesh(*m0) != nullptr);
    CHECK(renderer.GetMesh(*m2) != nullptr);

    /* Double-destroy and out-of-range destroy return errors cleanly. */
    CHECK_FALSE(renderer.DestroyMesh(rhi, *m1).has_value());
    CHECK_FALSE(renderer.DestroyMesh(rhi, {}).has_value());
    CHECK_FALSE(renderer.DestroyMesh(rhi, {9999u, 1u}).has_value());

    auto m_reused = renderer.UploadMesh(rhi, tri_mesh);
    REQUIRE(m_reused.has_value());
    CHECK(m_reused->index == m1->index);
    CHECK(m_reused->version != m1->version);
    CHECK(renderer.GetMesh(*m_reused) != nullptr);

    /* The stale handle resolves to nothing although its slot is occupied again. */
    CHECK(renderer.GetMesh(*m1) == nullptr);
    CHECK_FALSE(renderer.DestroyMesh(rhi, *m1).has_value());
    CHECK_FALSE(renderer.UpdateMeshDynamic(rhi, *m1, tri_mesh.vertices, tri_mesh.indices));
    CHECK(renderer.GetMesh(*m_reused) != nullptr);

    /* Material free-slot reuse and custom_pipeline/custom_data_slot fields. */
    mosaic::gfx_3d::GpuMaterial mat_a{};
    mat_a.custom_data_slot = 42u;
    const auto mat0 = renderer.CreateMaterial(mat_a);
    const auto mat1 = renderer.CreateMaterial(mat_a);
    REQUIRE(mat0.has_value());
    REQUIRE(mat1.has_value());
    CHECK(mat0->index == 0u);
    CHECK(mat1->index == 1u);
    REQUIRE(renderer.GetMaterial(*mat0) != nullptr);
    CHECK(renderer.GetMaterial(*mat0)->custom_data_slot == 42u);

    REQUIRE(renderer.DestroyMaterial(*mat0).has_value());
    CHECK(renderer.GetMaterial(*mat0) == nullptr);
    CHECK_FALSE(renderer.DestroyMaterial(*mat0).has_value());
    CHECK_FALSE(renderer.DestroyMaterial({}).has_value());
    CHECK_FALSE(renderer.DestroyMaterial({9999u, 1u}).has_value());

    mosaic::gfx_3d::GpuMaterial mat_b{};
    mat_b.custom_data_slot = 77u;
    const auto mat_reused = renderer.CreateMaterial(mat_b);
    REQUIRE(mat_reused.has_value());
    CHECK(mat_reused->index == mat0->index);
    CHECK(mat_reused->version != mat0->version);
    REQUIRE(renderer.GetMaterial(*mat_reused) != nullptr);
    CHECK(renderer.GetMaterial(*mat_reused)->custom_data_slot == 77u);
    CHECK(renderer.GetMaterial(*mat0) == nullptr);
    CHECK_FALSE(renderer.UpdateMaterial(*mat0, mat_a).has_value());
    CHECK(renderer.GetMaterial(*mat_reused)->custom_data_slot == 77u);

    /* Handles issued before DestroyAll stay stale after the slots are reused. */
    renderer.DestroyAll(rhi);
    CHECK(renderer.GetMesh(*m0) == nullptr);
    CHECK(renderer.GetMaterial(*mat_reused) == nullptr);
    const auto after = renderer.UploadMesh(rhi, tri_mesh);
    const auto mat_after = renderer.CreateMaterial(mat_a);
    REQUIRE(after.has_value());
    REQUIRE(mat_after.has_value());
    CHECK(renderer.GetMesh(*m0) == nullptr);
    CHECK(renderer.GetMaterial(*mat_reused) == nullptr);
    CHECK(renderer.GetMaterial(*mat1) == nullptr);
    renderer.DestroyAll(rhi);
  }

  TEST_CASE("GpuScene UpdateMeshDynamic resizes vertices, indices, and AABB") {
    auto dev_res = mosaic::rhi::RhiDevice::Create({.presentation_window = {}, .validation = false});
    if (!dev_res) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
      REQUIRE_MESSAGE(dev_res.has_value(),
                      "Null RHI RhiDevice::Create failed: ", dev_res.error().message);
#else
      MESSAGE("Skipping: no RHI device: ", dev_res.error().message);
      return;
#endif
    }
    auto &rhi = **dev_res;

    mosaic::gfx_3d::GpuScene renderer;

    const std::array<mosaic::assets::MeshVertex, 3> tri = {{
        {.px = 0.0f, .py = 0.0f, .pz = 0.0f, .ny = 1.0f},
        {.px = 1.0f, .py = 0.0f, .pz = 0.0f, .ny = 1.0f},
        {.px = 0.0f, .py = 1.0f, .pz = 0.0f, .ny = 1.0f},
    }};
    const std::array<u32, 3> tri_idx = {0u, 1u, 2u};

    mosaic::assets::LoadedMesh init_mesh{};
    init_mesh.vertices.assign(tri.begin(), tri.end());
    init_mesh.indices.assign(tri_idx.begin(), tri_idx.end());
    auto mesh_id = renderer.UploadMesh(rhi, init_mesh);
    REQUIRE(mesh_id.has_value());

    const auto *initial = renderer.GetMesh(*mesh_id);
    REQUIRE(initial != nullptr);
    CHECK(initial->vertex_count == 3u);
    CHECK(initial->index_count == 3u);
    const auto old_vb = initial->vertex_buffer;
    const auto old_ib = initial->index_buffer;

    /* Grow to a 4-vertex, 6-index quad with larger bounds. */
    const std::array<mosaic::assets::MeshVertex, 4> quad = {{
        {.px = -2.0f, .py = -3.0f, .pz = 0.0f, .nz = 1.0f},
        {.px = 4.0f, .py = -3.0f, .pz = 0.0f, .nz = 1.0f},
        {.px = 4.0f, .py = 5.0f, .pz = 0.0f, .nz = 1.0f},
        {.px = -2.0f, .py = 5.0f, .pz = 0.0f, .nz = 1.0f},
    }};
    const std::array<u32, 6> quad_idx = {0u, 1u, 2u, 0u, 2u, 3u};

    auto grow_res = renderer.UpdateMeshDynamic(rhi, *mesh_id, quad, quad_idx);
    REQUIRE(grow_res.has_value());

    const auto *grown = renderer.GetMesh(*mesh_id);
    REQUIRE(grown != nullptr);
    CHECK(grown->vertex_count == 4u);
    CHECK(grown->index_count == 6u);
    CHECK(grown->vertex_buffer != old_vb);
    CHECK(grown->index_buffer != old_ib);
    CHECK(grown->aabb_min.x == doctest::Approx(-2.0f));
    CHECK(grown->aabb_min.y == doctest::Approx(-3.0f));
    CHECK(grown->aabb_max.x == doctest::Approx(4.0f));
    CHECK(grown->aabb_max.y == doctest::Approx(5.0f));

    /* Shrink back to 3 vertices / 3 indices. */
    auto shrink_res = renderer.UpdateMeshDynamic(rhi, *mesh_id, tri, tri_idx);
    REQUIRE(shrink_res.has_value());
    const auto *shrunk = renderer.GetMesh(*mesh_id);
    REQUIRE(shrunk != nullptr);
    CHECK(shrunk->vertex_count == 3u);
    CHECK(shrunk->index_count == 3u);

    /* Reject updates on destroyed or invalid mesh IDs. */
    REQUIRE(renderer.DestroyMesh(rhi, *mesh_id).has_value());
    CHECK_FALSE(renderer.UpdateMeshDynamic(rhi, *mesh_id, tri, tri_idx).has_value());

    renderer.DestroyAll(rhi);
  }

#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
  TEST_CASE("GpuCullPass dynamically grows past 4096 objects without dropping draws") {
    auto dev_res = mosaic::rhi::RhiDevice::Create({.presentation_window = {}, .validation = false});
    if (!dev_res) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
      REQUIRE_MESSAGE(dev_res.has_value(),
                      "Null RHI RhiDevice::Create failed: ", dev_res.error().message);
#else
      MESSAGE("Skipping: no RHI device: ", dev_res.error().message);
      return;
#endif
    }
    auto &rhi = **dev_res;

    const mosaic::test::StubShaders shaders;
    auto cull_res =
        mosaic::gfx_3d::GpuCullPass::Create(rhi, shaders.Get(), {.max_commands = 4096u});
    REQUIRE(cull_res.has_value());
    auto cull_pass = std::move(*cull_res);
    CHECK(cull_pass.MaxCommands() == 4096u);

    mosaic::gfx_3d::GpuScene scene;
    const std::array<mosaic::assets::MeshVertex, 3> tri = {{
        {.px = 0.0f, .py = 0.0f, .pz = 0.0f, .ny = 1.0f},
        {.px = 1.0f, .py = 0.0f, .pz = 0.0f, .ny = 1.0f},
        {.px = 0.0f, .py = 0.0f, .pz = 1.0f, .ny = 1.0f},
    }};
    const std::array<u32, 3> tri_idx = {0u, 1u, 2u};
    mosaic::assets::LoadedMesh cull_mesh{};
    cull_mesh.vertices.assign(tri.begin(), tri.end());
    cull_mesh.indices.assign(tri_idx.begin(), tri_idx.end());
    auto mesh_id = scene.UploadMesh(rhi, cull_mesh);
    REQUIRE(mesh_id.has_value());
    auto mat_id = scene.CreateMaterial({});
    REQUIRE(mat_id.has_value());

    constexpr u32 kObjectCount = 5000u;
    scene.ClearQueue();
    for (u32 i = 0u; i < kObjectCount; ++i) {
      mosaic::gfx_3d::RenderObject obj{};
      obj.mesh = *mesh_id;
      obj.material = *mat_id;
      obj.model =
          glm::translate(glm::mat4{1.0f}, glm::vec3{static_cast<f32>(i % 100u) * 0.05f, 0.0f,
                                                    static_cast<f32>(i / 100u) * -0.05f});
      scene.Submit(obj);
    }

    const glm::mat4 vp =
        mosaic::gfx_3d::ReverseZPerspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 1000.0f) *
        glm::lookAt(glm::vec3{0.0f, 5.0f, 10.0f}, glm::vec3{0.0f, 0.0f, 0.0f},
                    glm::vec3{0.0f, 1.0f, 0.0f});

    mosaic::gfx::RenderContext ctx;
    REQUIRE(ctx.Initialize(rhi, {.width = 64u, .height = 64u, .create_swapchain = false}));
    auto frame = ctx.BeginFrame(rhi);
    REQUIRE(frame.has_value());
    u32 dispatched = 0u;
    const auto indirect = cull_pass.AddToGraph(
        *frame, {.scene = &scene, .view_proj = vp, .out_submitted = &dispatched});
    CHECK(indirect.IsValid());
    /* A pass whose output nothing reads is culled from the graph. */
    frame->AddPass("Consume")
        .ReadBuffer(indirect, mosaic::rhi::PipelineStage::VertexShader)
        .SideEffect(true)
        .Execute([](mosaic::gfx::RenderPassCtx &) -> mosaic::VoidResult { return {}; });
    REQUIRE(ctx.EndFrame(rhi, *frame));
    CHECK(dispatched == kObjectCount);
    CHECK(cull_pass.MaxCommands() >= kObjectCount);

    ctx.Destroy(rhi);
    cull_pass.Destroy();
    scene.DestroyAll(rhi);
  }
#endif

  TEST_CASE("HudRenderer textured rect, 9-slice, nested scissor batching, and hit testing") {
    mosaic::gfx::HudRenderer hud;

    /* Untextured rect + textured rect produce 2 batches. */
    hud.DrawRect(0.0f, 0.0f, 100.0f, 40.0f, {1.0f, 1.0f, 1.0f, 1.0f});
    hud.DrawTexturedRect(10.0f, 10.0f, 32.0f, 32.0f, 7u, 2u, {1.0f, 1.0f, 1.0f, 1.0f}, {0.0f, 0.0f},
                         {0.5f, 0.5f});
    CHECK(hud.QuadCount() == 2u);
    REQUIRE(hud.Batches().size() == 2u);
    CHECK(hud.Batches()[0].texture_slot == 0u);
    CHECK(hud.Batches()[1].texture_slot == 7u);
    CHECK(hud.Batches()[1].sampler_slot == 2u);

    /* 9-slice with same texture coalesces into the active batch (9 quads added). */
    hud.DrawNineSlice(50.0f, 50.0f, 120.0f, 80.0f, 8.0f, 8.0f, 8.0f, 8.0f, 7u, 2u, 64.0f, 64.0f);
    CHECK(hud.QuadCount() == 11u);
    CHECK(hud.Batches().size() == 2u);
    CHECK(hud.Batches()[1].vertex_count == 60u);

    /* Nested scissor intersection creates a new batch with intersected bounds. */
    hud.PushScissor(10, 20, 100u, 80u);
    hud.PushScissor(50, 40, 200u, 30u);
    hud.DrawTexturedRect(55.0f, 45.0f, 20.0f, 20.0f, 7u, 2u);
    hud.PopScissor();
    hud.PopScissor();

    REQUIRE(hud.Batches().size() == 3u);
    CHECK(hud.Batches()[2].scissor.enabled);
    CHECK(hud.Batches()[2].scissor.x == 50);
    CHECK(hud.Batches()[2].scissor.y == 40);
    CHECK(hud.Batches()[2].scissor.width == 60u);
    CHECK(hud.Batches()[2].scissor.height == 30u);

    /* HitTestRect boundary checks (half-open [x, x+w) x [y, y+h)). */
    CHECK(mosaic::gfx::HudRenderer::HitTestRect(10.0f, 20.0f, 10.0f, 20.0f, 50.0f, 30.0f));
    CHECK(mosaic::gfx::HudRenderer::HitTestRect(59.5f, 49.5f, 10.0f, 20.0f, 50.0f, 30.0f));
    CHECK(!mosaic::gfx::HudRenderer::HitTestRect(60.0f, 25.0f, 10.0f, 20.0f, 50.0f, 30.0f));
    CHECK(!mosaic::gfx::HudRenderer::HitTestRect(25.0f, 50.0f, 10.0f, 20.0f, 50.0f, 30.0f));
    CHECK(!mosaic::gfx::HudRenderer::HitTestRect(15.0f, 25.0f, 10.0f, 20.0f, 0.0f, 30.0f));

    /* Verify FrameUniforms 736-byte ABI includes clip_plane. */
    CHECK(sizeof(mosaic::gfx_3d::FrameUniforms) == 736u);
  }

  TEST_CASE("UploadTexture2DCompressed and UpdateTexture2D succeed on Null backend") {
    auto dev_res = mosaic::rhi::RhiDevice::Create({.presentation_window = {}, .validation = false});
    if (!dev_res) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
      REQUIRE_MESSAGE(dev_res.has_value(),
                      "Null RHI RhiDevice::Create failed: ", dev_res.error().message);
#else
      MESSAGE("Skipping: no RHI device: ", dev_res.error().message);
      return;
#endif
    }
    auto &rhi = **dev_res;

    auto up_res = mosaic::gfx::StagingUploader::Create(rhi);
    REQUIRE(up_res.has_value());
    auto uploader = std::move(*up_res);

    auto enc_res = rhi.BeginCommands(mosaic::rhi::QueueType::Graphics);
    REQUIRE(enc_res.has_value());
    auto enc = std::move(*enc_res);

    /* 8x8 BC7 (2x2 blocks * 16B = 64B) + 4x4 BC7 (1x1 block * 16B = 16B). */
    std::vector<u8> mip0(64u, 0xAAu);
    std::vector<u8> mip1(16u, 0x55u);
    const std::array<std::span<const u8>, 2> bc7_mips = {mip0, mip1};
    auto bc7_res = mosaic::gfx::UploadTexture2DCompressed(
        rhi, uploader, enc, 8u, 8u, mosaic::rhi::Format::BC7_UNORM_SRGB, bc7_mips);
    REQUIRE(bc7_res.has_value());
    CHECK(bc7_res->mip_levels == 2u);
    CHECK(bc7_res->width == 8u);
    CHECK(bc7_res->height == 8u);

    /* Create and dynamically update a 4x4 RGBA8 procedural texture. */
    std::vector<u8> rgba_initial(4u * 4u * 4u, 0x20u);
    auto dyn_res = mosaic::gfx::UploadTexture2D(rhi, uploader, enc, 4u, 4u, rgba_initial,
                                                mosaic::rhi::Format::R8G8B8A8_UNORM, true);
    REQUIRE(dyn_res.has_value());
    /* The color space travels with the texture, for the mips of later updates. */
    CHECK_FALSE(dyn_res->srgb);

    std::vector<u8> rgba_updated(4u * 4u * 4u, 0xF0u);
    auto upd_res = mosaic::gfx::UpdateTexture2D(rhi, uploader, enc, *dyn_res, rgba_updated, true);
    REQUIRE(upd_res.has_value());

    auto pt_res = rhi.Submit(std::move(enc));
    REQUIRE(pt_res.has_value());
    (void)rhi.Wait(*pt_res);
    (void)rhi.CollectGarbage();

    mosaic::gfx::GpuTexture2D bc7_tex = *bc7_res;
    mosaic::gfx::GpuTexture2D dyn_tex = *dyn_res;
    mosaic::gfx::DestroyTexture2D(rhi, bc7_tex);
    mosaic::gfx::DestroyTexture2D(rhi, dyn_tex);
  }

  TEST_CASE("HudFontAtlas bakes TTF memory, rejects malformed data, uploads, and emits DrawTextTtf "
            "quads") {
    /* Malformed, empty, and invalid-dimension inputs are cleanly rejected. */
    CHECK(!mosaic::gfx::HudFontAtlas::BakeFromTtfMemory({}, 24.0f).has_value());
    const std::array<u8, 32> garbage = {0xDE, 0xAD, 0xBE, 0xEF, 1, 2, 3, 4};
    CHECK(!mosaic::gfx::HudFontAtlas::BakeFromTtfMemory(garbage, 24.0f).has_value());
    CHECK(!mosaic::gfx::HudFontAtlas::BakeFromTtfMemory(garbage, 0.0f).has_value());
    CHECK(!mosaic::gfx::HudFontAtlas::BakeFromTtfMemory(garbage, 24.0f, 0u, 512u).has_value());

    /* Bake a real system TrueType font if available and test Null-RHI upload. */
    const std::array<const char *, 3> kFontCandidates = {
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/noto/NotoMono-Regular.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
    };
    std::vector<u8> ttf_bytes;
    for (const char *path : kFontCandidates) {
      if (std::filesystem::exists(path)) {
        std::ifstream ifs(path, std::ios::binary | std::ios::ate);
        const std::streamsize sz = ifs.tellg();
        if (sz > 0) {
          ttf_bytes.resize(static_cast<size_t>(sz));
          ifs.seekg(0, std::ios::beg);
          if (ifs.read(reinterpret_cast<char *>(ttf_bytes.data()), sz)) {
            break;
          }
          ttf_bytes.clear();
        }
      }
    }

    if (!ttf_bytes.empty()) {
      auto atlas_res = mosaic::gfx::HudFontAtlas::BakeFromTtfMemory(ttf_bytes, 24.0f, 512u, 512u);
      REQUIRE(atlas_res.has_value());
      CHECK(atlas_res->atlas_w == 512u);
      CHECK(atlas_res->atlas_h == 512u);
      CHECK(atlas_res->pixels_rgba8.size() == 512u * 512u * 4u);
      CHECK(atlas_res->ascent > 0.0f);
      CHECK(atlas_res->line_height > 0.0f);

      const auto &glyph_a = atlas_res->glyphs[static_cast<size_t>('A' - 32)];
      CHECK(glyph_a.xadvance > 0.0f);
      CHECK(glyph_a.x1 > glyph_a.x0);
      CHECK(glyph_a.y1 > glyph_a.y0);
      CHECK(glyph_a.u1 > glyph_a.u0);
      CHECK(glyph_a.v1 > glyph_a.v0);

      u64 non_zero_alpha = 0u;
      for (size_t i = 3u; i < atlas_res->pixels_rgba8.size(); i += 4u) {
        if (atlas_res->pixels_rgba8[i] > 0u) {
          ++non_zero_alpha;
        }
      }
      CHECK(non_zero_alpha > 0u);

      auto dev_res =
          mosaic::rhi::RhiDevice::Create({.presentation_window = {}, .validation = false});
      if (!dev_res) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
        REQUIRE_MESSAGE(dev_res.has_value(),
                        "Null RHI RhiDevice::Create failed: ", dev_res.error().message);
#else
        MESSAGE("Skipping font GPU upload: no RHI device: ", dev_res.error().message);
#endif
      } else {
        auto &rhi = **dev_res;
        auto samp_res = rhi.CreateSampler(mosaic::rhi::SamplerDesc{});
        REQUIRE(samp_res.has_value());

        auto uploader = mosaic::gfx::StagingUploader::Create(rhi, 2u * 1024u * 1024u);
        REQUIRE(uploader.has_value());
        auto encoder = rhi.BeginCommands(mosaic::rhi::QueueType::Graphics);
        REQUIRE(encoder.has_value());
        auto up_res = atlas_res->Upload(rhi, *uploader, *encoder, *samp_res);
        REQUIRE(up_res.has_value());
        auto submitted = uploader->Submit(rhi, std::move(*encoder));
        REQUIRE(submitted.has_value());
        REQUIRE(rhi.Wait(*submitted).has_value());
        CHECK(static_cast<bool>(atlas_res->texture));
        atlas_res->Shutdown(rhi);
        CHECK(!static_cast<bool>(atlas_res->texture));
        CHECK(atlas_res->texture_slot == 0u);
        (void)rhi.Destroy(*samp_res);
      }
    }

    /* Synthetic HudFontAtlas verifies exact DrawTextTtf quad, UV, and advance emission. */
    mosaic::gfx::HudFontAtlas synth{};
    synth.atlas_w = 128u;
    synth.atlas_h = 128u;
    synth.pixel_height = 16.0f;
    synth.ascent = 12.0f;
    synth.line_height = 20.0f;
    synth.texture_slot = 11u;
    synth.sampler_slot = 3u;

    synth.glyphs[static_cast<size_t>(' ' - 32)].xadvance = 6.0f;
    synth.glyphs[static_cast<size_t>('A' - 32)] = mosaic::gfx::HudGlyphMetrics{
        .x0 = 0.0f,
        .y0 = 0.0f,
        .x1 = 10.0f,
        .y1 = 12.0f,
        .u0 = 0.0f,
        .v0 = 0.0f,
        .u1 = 10.0f / 128.0f,
        .v1 = 12.0f / 128.0f,
        .xoff = 1.0f,
        .yoff = -10.0f,
        .xadvance = 12.0f,
    };
    synth.glyphs[static_cast<size_t>('B' - 32)] = mosaic::gfx::HudGlyphMetrics{
        .x0 = 16.0f,
        .y0 = 0.0f,
        .x1 = 24.0f,
        .y1 = 12.0f,
        .u0 = 16.0f / 128.0f,
        .v0 = 0.0f,
        .u1 = 24.0f / 128.0f,
        .v1 = 12.0f / 128.0f,
        .xoff = 0.5f,
        .yoff = -10.0f,
        .xadvance = 10.0f,
    };

    mosaic::gfx::HudRenderer hud;
    hud.DrawTextTtf(synth, 10.0f, 20.0f, "A B\nA", {1.0f, 1.0f, 1.0f, 1.0f});

    /* 3 visible glyphs ('A', 'B', 'A') coalesced into 1 textured batch. */
    CHECK(hud.QuadCount() == 3u);
    REQUIRE(hud.Batches().size() == 1u);
    CHECK(hud.Batches()[0].texture_slot == 11u);
    CHECK(hud.Batches()[0].sampler_slot == 3u);
    CHECK(hud.Batches()[0].vertex_count == 18u);

    const auto verts = hud.Vertices();
    REQUIRE(verts.size() == 18u);
    /* First 'A': x = 10 + 1 = 11, y = (20 + 12) - 10 = 22. */
    CHECK(verts[0].px == doctest::Approx(11.0f));
    CHECK(verts[0].py == doctest::Approx(22.0f));
    CHECK(verts[0].u == doctest::Approx(0.0f));
    CHECK(verts[2].u == doctest::Approx(10.0f / 128.0f));
    /* 'B' after 'A' (12) + ' ' (6): x = 10 + 18 + 0.5 = 28.5. */
    CHECK(verts[6].px == doctest::Approx(28.5f));
    CHECK(verts[6].py == doctest::Approx(22.0f));
    CHECK(verts[6].u == doctest::Approx(16.0f / 128.0f));
    /* Second-line 'A': x = 10 + 1 = 11, y = (20 + 12 + 20) - 10 = 42. */
    CHECK(verts[12].px == doctest::Approx(11.0f));
    CHECK(verts[12].py == doctest::Approx(42.0f));
  }

  TEST_CASE(
      "Entity picking ScreenPointToRay (Reverse-Z and standard-Z), PickNearest, and PickAll") {
    const glm::vec2 viewport{1280.0f, 720.0f};
    const f32 aspect = viewport.x / viewport.y;
    const glm::mat4 view = glm::lookAt(glm::vec3{0.0f, 0.0f, 0.0f}, glm::vec3{0.0f, 0.0f, -1.0f},
                                       glm::vec3{0.0f, 1.0f, 0.0f});

    /* Reverse-Z center and corner rays. */
    const glm::mat4 rev_proj =
        mosaic::gfx_3d::ReverseZPerspective(glm::radians(60.0f), aspect, 0.1f, 500.0f);
    const glm::mat4 inv_rev_vp = glm::inverse(rev_proj * view);
    const auto rev_center =
        mosaic::gfx_3d::ScreenPointToRay({640.0f, 360.0f}, viewport, inv_rev_vp, true);
    CHECK(glm::length(rev_center.direction) == doctest::Approx(1.0f).epsilon(1e-4f));
    CHECK(rev_center.direction.x == doctest::Approx(0.0f).epsilon(1e-4f));
    CHECK(rev_center.direction.y == doctest::Approx(0.0f).epsilon(1e-4f));
    CHECK(rev_center.direction.z == doctest::Approx(-1.0f).epsilon(1e-4f));

    const auto rev_tl = mosaic::gfx_3d::ScreenPointToRay({0.0f, 0.0f}, viewport, inv_rev_vp, true);
    const auto rev_br = mosaic::gfx_3d::ScreenPointToRay(viewport, viewport, inv_rev_vp, true);
    CHECK(rev_tl.direction.x < 0.0f);
    CHECK(rev_tl.direction.y > 0.0f);
    CHECK(rev_tl.direction.z < 0.0f);
    CHECK(rev_br.direction.x > 0.0f);
    CHECK(rev_br.direction.y < 0.0f);
    CHECK(rev_br.direction.z < 0.0f);

    /* Standard [0,1] Z center and corner rays. */
    const glm::mat4 std_proj = glm::perspective(glm::radians(60.0f), aspect, 0.1f, 500.0f);
    const glm::mat4 inv_std_vp = glm::inverse(std_proj * view);
    const auto std_center =
        mosaic::gfx_3d::ScreenPointToRay({640.0f, 360.0f}, viewport, inv_std_vp, false);
    CHECK(std_center.direction.x == doctest::Approx(0.0f).epsilon(1e-4f));
    CHECK(std_center.direction.y == doctest::Approx(0.0f).epsilon(1e-4f));
    CHECK(std_center.direction.z == doctest::Approx(-1.0f).epsilon(1e-4f));
    const auto std_tr =
        mosaic::gfx_3d::ScreenPointToRay({1280.0f, 0.0f}, viewport, inv_std_vp, false);
    CHECK(std_tr.direction.x > 0.0f);
    CHECK(std_tr.direction.y > 0.0f);
    CHECK(std_tr.direction.z < 0.0f);

    /* Populate DynamicBvh with 3 inline boxes and 1 off-axis box. */
    mosaic::spatial::DynamicBvh bvh;
    bvh.Insert(30u,
               mosaic::world::AABB{glm::vec3{-1.0f, -1.0f, -26.0f}, glm::vec3{1.0f, 1.0f, -24.0f}});
    bvh.Insert(10u,
               mosaic::world::AABB{glm::vec3{-1.0f, -1.0f, -6.0f}, glm::vec3{1.0f, 1.0f, -4.0f}});
    bvh.Insert(20u,
               mosaic::world::AABB{glm::vec3{-1.0f, -1.0f, -13.0f}, glm::vec3{1.0f, 1.0f, -11.0f}});
    bvh.Insert(99u,
               mosaic::world::AABB{glm::vec3{40.0f, -1.0f, -6.0f}, glm::vec3{42.0f, 1.0f, -4.0f}});

    const auto nearest = mosaic::gfx_3d::PickNearest(bvh, rev_center, 100.0f);
    REQUIRE(nearest.has_value());
    CHECK(nearest->id == 10u);
    CHECK(nearest->distance == doctest::Approx(3.9f).epsilon(1e-2f));
    CHECK(nearest->point.z == doctest::Approx(-4.0f).epsilon(1e-2f));

    /* Miss when max_dist stops short of the first box. */
    CHECK(!mosaic::gfx_3d::PickNearest(bvh, rev_center, 2.0f).has_value());

    /* PickAll returns all intersected entities sorted front-to-back. */
    const auto all_hits = mosaic::gfx_3d::PickAll(bvh, rev_center, 100.0f);
    REQUIRE(all_hits.size() == 3u);
    CHECK(all_hits[0].id == 10u);
    CHECK(all_hits[1].id == 20u);
    CHECK(all_hits[2].id == 30u);
    CHECK(all_hits[0].distance < all_hits[1].distance);
    CHECK(all_hits[1].distance < all_hits[2].distance);

    /* max_dist cutoff filters out the farthest box. */
    const auto mid_hits = mosaic::gfx_3d::PickAll(bvh, rev_center, 15.0f);
    REQUIRE(mid_hits.size() == 2u);
    CHECK(mid_hits[0].id == 10u);
    CHECK(mid_hits[1].id == 20u);
  }

  TEST_CASE("EntityPicker returns the rendered entity under a viewport position") {
    using namespace mosaic;
    gfx_3d::GpuScene scene;
    const auto mesh =
        scene.RegisterExternalMesh({.vertex_buffer = rhi::BufferHandle::FromBits(0x101u),
                                    .index_buffer = rhi::BufferHandle::FromBits(0x202u),
                                    .vertex_count = 24u,
                                    .index_count = 36u,
                                    .aabb_min = glm::vec3{-0.5f},
                                    .aabb_max = glm::vec3{0.5f},
                                    .owns_buffers = false});
    REQUIRE(mesh.has_value());
    const auto material = scene.CreateMaterial({});
    REQUIRE(material.has_value());

    ecs::World world;
    const auto spawn = [&](glm::vec3 position, glm::vec3 scale = glm::vec3{1.0f}) {
      const ecs::Entity entity = world.Create();
      auto &transform = world.Add<ecs::TransformComponent>(entity);
      transform.position = position;
      transform.scale = scale;
      auto &ref = world.Add<ecs::RenderMeshRefComponent>(entity);
      ref.mesh = *mesh;
      ref.material = *material;
      return entity;
    };
    const gfx_3d::RenderCameraDesc camera{
        .view =
            glm::lookAt(glm::vec3{0.0f}, glm::vec3{0.0f, 0.0f, -1.0f}, glm::vec3{0.0f, 1.0f, 0.0f}),
        .proj = gfx_3d::ReverseZPerspective(glm::radians(90.0f), 1.0f, 0.1f, 100.0f)};
    constexpr glm::vec2 kCenter{0.5f};

    gfx_3d::EntityPicker picker;
    CHECK_FALSE(picker.Pick(kCenter, camera).has_value());

    const ecs::Entity far_box = spawn({0.0f, 0.0f, -20.0f}, glm::vec3{4.0f});
    const ecs::Entity near_box = spawn({0.0f, 0.0f, -5.0f}, {2.0f, 2.0f, 2.0f});
    const ecs::Entity upper_right = spawn({5.0f, 5.0f, -10.0f}, glm::vec3{2.0f});
    const ecs::Entity room = spawn(glm::vec3{0.0f}, glm::vec3{60.0f});
    picker.Rebuild(world, scene);
    CHECK(picker.Count() == 4u);

    const auto hit = picker.Pick(kCenter, camera);
    REQUIRE(hit.has_value());
    CHECK(hit->entity == near_box);
    CHECK(hit->hit_distance == doctest::Approx(3.9f));
    CHECK(hit->world_pos.z == doctest::Approx(-4.0f));

    /* x = y = 5 at depth 10 with a 90 degree view. */
    const auto corner = picker.Pick({0.75f, 0.25f}, camera);
    REQUIRE(corner.has_value());
    CHECK(corner->entity == upper_right);

    /* The room around the camera is the last resort. */
    const auto wall = picker.Pick({0.1f, 0.9f}, camera);
    REQUIRE(wall.has_value());
    CHECK(wall->entity == room);
    CHECK_FALSE(picker.Pick({1.1f, 0.5f}, camera).has_value());
    CHECK_FALSE(picker.Pick({NAN, 0.5f}, camera).has_value());

    /* Layers and visibility let the ray through to what is behind. */
    world.Get<ecs::RenderMeshRefComponent>(near_box).layer_mask = 2u;
    picker.Rebuild(world, scene);
    CHECK(picker.Pick(kCenter, camera, 100.0f, 1u)->entity == far_box);
    world.Get<ecs::RenderMeshRefComponent>(near_box).visible = false;
    picker.Rebuild(world, scene);
    CHECK(picker.Pick(kCenter, camera)->entity == far_box);
    CHECK(picker.Pick(kCenter, camera, 5.0f)->entity == room);

    /* A thin box turned by 45 degrees misses where only its world-space bounds are. */
    world.Destroy(room);
    world.Destroy(far_box);
    const ecs::Entity beam = spawn({0.0f, 0.0f, -10.0f}, {10.0f, 0.2f, 0.2f});
    world.Get<ecs::TransformComponent>(beam).rotation =
        glm::angleAxis(glm::radians(45.0f), glm::vec3{0.0f, 0.0f, 1.0f});
    picker.Rebuild(world, scene);
    CHECK(picker.Pick({0.6f, 0.4f}, camera)->entity == beam);
    CHECK_FALSE(picker.Pick({0.6f, 0.6f}, camera).has_value());

    /* Scaled flat, so without an inverse. */
    world.Get<ecs::TransformComponent>(beam).scale = {4.0f, 4.0f, 0.0f};
    picker.Rebuild(world, scene);
    CHECK(picker.Pick(kCenter, camera)->hit_distance == doctest::Approx(9.9f));
  }

  TEST_CASE("UploadMeshDeviceLocal keeps earlier meshes when a later one grows the mega-buffer") {
    auto dev_res = mosaic::rhi::RhiDevice::Create({});
    if (!dev_res) {
      MESSAGE("Skipping: no RHI device: ", dev_res.error().message);
      return;
    }
    auto &dev = **dev_res;
    mosaic::assets::LoadedMesh first;
    first.vertices.resize(4u);
    first.indices = {0u, 1u, 2u, 2u, 1u, 3u};
    for (u32 i = 0u; i < 4u; ++i) {
      first.vertices[i].px = static_cast<f32>(i) + 1.0f;
    }
    mosaic::assets::LoadedMesh second = first;
    second.vertices.resize(12u, second.vertices.front());
    second.indices.resize(24u, 3u);

    for (const auto memory :
         {mosaic::rhi::MemoryAccess::Upload, mosaic::rhi::MemoryAccess::Device}) {
      mosaic::gfx_3d::GpuScene scene;
      REQUIRE(scene
                  .EnableMegaBuffer(dev, {.initial_vertex_capacity = 8u,
                                          .initial_index_capacity = 12u,
                                          .memory = memory})
                  .has_value());
      auto uploader = mosaic::gfx::StagingUploader::Create(dev);
      REQUIRE(uploader.has_value());
      auto enc = dev.BeginCommands(mosaic::rhi::QueueType::Graphics);
      REQUIRE(enc.has_value());
      REQUIRE(scene.UploadMeshDeviceLocal(dev, *uploader, *enc, first).has_value());
      REQUIRE(scene.UploadMeshDeviceLocal(dev, *uploader, *enc, second).has_value());
      CHECK(scene.MegaVertexCapacity() >= 16u);
      CHECK(scene.MegaIndexCapacity() >= 30u);

      /* The first mesh starts both buffers; read them back after the copies ran. */
      const u64 vb_bytes = first.vertices.size() * sizeof(first.vertices[0]);
      const u64 ib_bytes = first.indices.size() * sizeof(u32);
      auto readback = dev.CreateBuffer({.size = vb_bytes + ib_bytes,
                                        .usage = mosaic::rhi::BufferUsage::TransferDestination,
                                        .memory = mosaic::rhi::MemoryAccess::Readback});
      REQUIRE(readback.has_value());
      for (const auto handle : {scene.MegaVertexBuffer().handle, scene.MegaIndexBuffer().handle}) {
        REQUIRE(enc->Barrier(mosaic::rhi::BufferBarrier{
                                 .buffer = handle,
                                 .before = {mosaic::rhi::PipelineStage::AllCommands,
                                            mosaic::rhi::AccessFlags::MemoryWrite},
                                 .after = {mosaic::rhi::PipelineStage::Transfer,
                                           mosaic::rhi::AccessFlags::TransferRead},
                             })
                    .has_value());
      }
      REQUIRE(enc->CopyBuffer(scene.MegaVertexBuffer().handle, *readback, {.size = vb_bytes})
                  .has_value());
      REQUIRE(enc->CopyBuffer(scene.MegaIndexBuffer().handle, *readback,
                              {.destination_offset = vb_bytes, .size = ib_bytes})
                  .has_value());
      auto point = uploader->Submit(dev, std::move(*enc));
      REQUIRE(point.has_value());
      REQUIRE(dev.Wait(*point).has_value());
      REQUIRE(dev.InvalidateMappedBuffer(*readback).has_value());
      const auto mapped = dev.MapBuffer(*readback);
      REQUIRE(mapped.has_value());
      CHECK(std::memcmp(mapped->data(), first.vertices.data(), vb_bytes) == 0);
      CHECK(std::memcmp(mapped->data() + vb_bytes, first.indices.data(), ib_bytes) == 0);
      CHECK(dev.Destroy(*readback).has_value());
      scene.DestroyAll(dev);
    }
  }

  TEST_CASE("GpuScene unified bindless mega-buffer sub-allocates, coalesces freed ranges, and "
            "grows") {
    auto dev_res = mosaic::rhi::RhiDevice::Create({});
    if (!dev_res) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
      REQUIRE_MESSAGE(dev_res.has_value(),
                      "Null RHI RhiDevice::Create failed: ", dev_res.error().message);
#else
      MESSAGE("Skipping: no RHI device: ", dev_res.error().message);
      return;
#endif
    }
    auto &dev = **dev_res;

    mosaic::gfx_3d::GpuScene scene;
    REQUIRE(scene
                .EnableMegaBuffer(dev, {.initial_vertex_capacity = 8u,
                                        .initial_index_capacity = 12u,
                                        .memory = mosaic::rhi::MemoryAccess::Upload})
                .has_value());
    CHECK(scene.HasMegaBuffer());
    CHECK(scene.MegaVertexBuffer().IsValid());
    CHECK(scene.MegaIndexBuffer().IsValid());
    CHECK(scene.MegaVertexCapacity() == 8u);
    CHECK(scene.MegaIndexCapacity() == 12u);

    auto make_quad = [](f32 x) {
      mosaic::assets::LoadedMesh m;
      m.vertices = {
          {.px = x, .py = 0.0f, .pz = 0.0f},
          {.px = x + 1.0f, .py = 0.0f, .pz = 0.0f},
          {.px = x + 1.0f, .py = 1.0f, .pz = 0.0f},
          {.px = x, .py = 1.0f, .pz = 0.0f},
      };
      m.indices = {0u, 1u, 2u, 0u, 2u, 3u};
      return m;
    };

    auto m1 = scene.UploadMesh(dev, make_quad(0.0f));
    auto m2 = scene.UploadMesh(dev, make_quad(2.0f));
    REQUIRE(m1.has_value());
    REQUIRE(m2.has_value());

    const auto *g1 = scene.GetMesh(*m1);
    const auto *g2 = scene.GetMesh(*m2);
    REQUIRE(g1 != nullptr);
    REQUIRE(g2 != nullptr);
    CHECK(g1->in_mega_buffer);
    CHECK(g2->in_mega_buffer);
    CHECK(g1->vertex_buffer == scene.MegaVertexBuffer().handle);
    CHECK(g2->vertex_buffer == scene.MegaVertexBuffer().handle);
    CHECK(g1->index_buffer == scene.MegaIndexBuffer().handle);
    CHECK(g2->index_buffer == scene.MegaIndexBuffer().handle);
    CHECK(g1->vertex_offset == 0);
    CHECK(g2->vertex_offset == 4);
    CHECK(g1->first_index == 0u);
    CHECK(g2->first_index == 6u);
    CHECK(scene.MegaVertexUsed() == 8u);
    CHECK(scene.MegaIndexUsed() == 12u);

    /* Uploading a 3rd mesh triggers geometric growth and updates live handles. */
    auto m3 = scene.UploadMesh(dev, make_quad(4.0f));
    REQUIRE(m3.has_value());
    CHECK(scene.MegaVertexCapacity() >= 12u);
    CHECK(scene.MegaIndexCapacity() >= 18u);
    CHECK(scene.GetMesh(*m1)->vertex_buffer == scene.MegaVertexBuffer().handle);
    CHECK(scene.GetMesh(*m3)->vertex_offset == 8);
    CHECK(scene.GetMesh(*m3)->first_index == 12u);

    /* In-place vertex updates write the mesh's own mega-buffer range, never offset 0. */
    const mosaic::assets::LoadedMesh moved = make_quad(7.0f);
    REQUIRE(scene.UpdateMeshVertices(dev, *m2, moved.vertices).has_value());
    CHECK_FALSE(
        scene.UpdateMeshVertices(dev, *m2, std::span(moved.vertices).first(3u)).has_value());
    {
      auto mapped = dev.MapBuffer(scene.MegaVertexBuffer().handle);
      REQUIRE(mapped.has_value());
      auto vertex_at = [&](u32 index) {
        mosaic::assets::MeshVertex v{};
        std::memcpy(&v, mapped->data() + index * sizeof(mosaic::assets::MeshVertex), sizeof(v));
        return v;
      };
      CHECK(vertex_at(1u).px == doctest::Approx(1.0f));
      CHECK(vertex_at(4u).px == doctest::Approx(7.0f));
      CHECK(vertex_at(5u).px == doctest::Approx(8.0f));
    }

    /* Destroying m1 and m2 coalesces [0..8) vertices and [0..12) indices for reuse. */
    REQUIRE(scene.DestroyMesh(dev, *m1).has_value());
    REQUIRE(scene.DestroyMesh(dev, *m2).has_value());
    CHECK(scene.MegaVertexUsed() == 4u);
    CHECK(scene.MegaIndexUsed() == 6u);

    mosaic::assets::LoadedMesh big = make_quad(10.0f);
    big.vertices.insert(big.vertices.end(), big.vertices.begin(), big.vertices.end());
    big.indices.insert(big.indices.end(), big.indices.begin(), big.indices.end());
    auto m4 = scene.UploadMesh(dev, big);
    REQUIRE(m4.has_value());
    CHECK(scene.GetMesh(*m4)->vertex_offset == 0);
    CHECK(scene.GetMesh(*m4)->first_index == 0u);
  }

  TEST_CASE("GpuScene UpdateMeshStaged swaps ranges non-blockingly across all three paths") {
    auto dev_res = mosaic::rhi::RhiDevice::Create({});
    if (!dev_res) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
      REQUIRE_MESSAGE(dev_res.has_value(),
                      "Null RHI RhiDevice::Create failed: ", dev_res.error().message);
#else
      MESSAGE("Skipping: no RHI device: ", dev_res.error().message);
      return;
#endif
    }
    auto &dev = **dev_res;
    auto uploader = mosaic::gfx::StagingUploader::Create(dev);
    REQUIRE(uploader.has_value());

    mosaic::assets::LoadedMesh tri;
    tri.vertices = {
        {.px = 0.0f, .py = 0.0f, .pz = 0.0f},
        {.px = 1.0f, .py = 0.0f, .pz = 0.0f},
        {.px = 0.0f, .py = 1.0f, .pz = 0.0f},
    };
    tri.indices = {0u, 1u, 2u};

    mosaic::assets::LoadedMesh quad;
    quad.vertices = {
        {.px = -2.0f, .py = -2.0f, .pz = 0.0f},
        {.px = 2.0f, .py = -2.0f, .pz = 0.0f},
        {.px = 2.0f, .py = 2.0f, .pz = 0.0f},
        {.px = -2.0f, .py = 2.0f, .pz = 0.0f},
    };
    quad.indices = {0u, 1u, 2u, 0u, 2u, 3u};

    /* 1. Device mega-buffer copy-on-write path. */
    {
      mosaic::gfx_3d::GpuScene scene;
      REQUIRE(scene
                  .EnableMegaBuffer(dev, {.initial_vertex_capacity = 16u,
                                          .initial_index_capacity = 24u,
                                          .memory = mosaic::rhi::MemoryAccess::Device})
                  .has_value());
      auto enc1 = dev.BeginCommands(mosaic::rhi::QueueType::Graphics);
      REQUIRE(enc1.has_value());
      auto mesh = scene.UploadMeshDeviceLocal(dev, *uploader, *enc1, tri);
      REQUIRE(mesh.has_value());
      auto pt1 = uploader->Submit(dev, std::move(*enc1));
      REQUIRE(pt1.has_value());
      REQUIRE(dev.Wait(*pt1).has_value());

      auto enc2 = dev.BeginCommands(mosaic::rhi::QueueType::Graphics);
      REQUIRE(enc2.has_value());
      CHECK_FALSE(scene
                      .UpdateMeshStaged(dev, *uploader, *enc2, mosaic::gfx_3d::MeshHandle{},
                                        quad.vertices, quad.indices)
                      .has_value());
      CHECK_FALSE(
          scene.UpdateMeshStaged(dev, *uploader, *enc2, *mesh, {}, quad.indices).has_value());
      CHECK_FALSE(
          scene.UpdateMeshStaged(dev, *uploader, *enc2, *mesh, quad.vertices, {}).has_value());
      REQUIRE(scene.UpdateMeshStaged(dev, *uploader, *enc2, *mesh, quad.vertices, quad.indices)
                  .has_value());
      const auto *after = scene.GetMesh(*mesh);
      REQUIRE(after != nullptr);
      CHECK(after->in_mega_buffer);
      CHECK_FALSE(after->owns_buffers);
      CHECK(after->vertex_count == 4u);
      CHECK(after->index_count == 6u);
      CHECK(after->vertex_offset == 3);
      CHECK(after->first_index == 3u);
      CHECK(after->aabb_min.x == doctest::Approx(-2.0f));
      CHECK(after->aabb_max.x == doctest::Approx(2.0f));

      auto pt2 = uploader->Submit(dev, std::move(*enc2));
      REQUIRE(pt2.has_value());
      REQUIRE(dev.Wait(*pt2).has_value());
      scene.ClearQueue();
      CHECK(scene.MegaVertexUsed() == 4u);
      CHECK(scene.MegaIndexUsed() == 6u);
      scene.DestroyAll(dev);
    }

    /* 2. Upload mega-buffer copy-on-write path. */
    {
      mosaic::gfx_3d::GpuScene scene;
      REQUIRE(scene
                  .EnableMegaBuffer(dev, {.initial_vertex_capacity = 16u,
                                          .initial_index_capacity = 24u,
                                          .memory = mosaic::rhi::MemoryAccess::Upload})
                  .has_value());
      auto mesh = scene.UploadMesh(dev, tri);
      REQUIRE(mesh.has_value());
      auto enc = dev.BeginCommands(mosaic::rhi::QueueType::Graphics);
      REQUIRE(enc.has_value());
      REQUIRE(scene.UpdateMeshStaged(dev, *uploader, *enc, *mesh, quad.vertices, quad.indices)
                  .has_value());
      const auto *after = scene.GetMesh(*mesh);
      REQUIRE(after != nullptr);
      CHECK(after->in_mega_buffer);
      CHECK(after->vertex_count == 4u);
      CHECK(after->index_count == 6u);
      CHECK(after->aabb_max.y == doctest::Approx(2.0f));
      auto pt = dev.Submit(std::move(*enc));
      REQUIRE(pt.has_value());
      REQUIRE(dev.Wait(*pt).has_value());
      scene.ClearQueue();
      CHECK(scene.MegaVertexUsed() == 4u);
      CHECK(scene.MegaIndexUsed() == 6u);
      scene.DestroyAll(dev);
    }

    /* 3. Non-pooled device-local copy-on-write path. */
    {
      mosaic::gfx_3d::GpuScene scene;
      auto enc1 = dev.BeginCommands(mosaic::rhi::QueueType::Graphics);
      REQUIRE(enc1.has_value());
      auto mesh = scene.UploadMeshDeviceLocal(dev, *uploader, *enc1, tri);
      REQUIRE(mesh.has_value());
      const auto old_vb = scene.GetMesh(*mesh)->vertex_buffer;
      const auto old_ib = scene.GetMesh(*mesh)->index_buffer;
      auto pt1 = uploader->Submit(dev, std::move(*enc1));
      REQUIRE(pt1.has_value());
      REQUIRE(dev.Wait(*pt1).has_value());

      auto enc2 = dev.BeginCommands(mosaic::rhi::QueueType::Graphics);
      REQUIRE(enc2.has_value());
      REQUIRE(scene.UpdateMeshStaged(dev, *uploader, *enc2, *mesh, quad.vertices, quad.indices)
                  .has_value());
      const auto *after = scene.GetMesh(*mesh);
      REQUIRE(after != nullptr);
      CHECK(after->owns_buffers);
      CHECK_FALSE(after->in_mega_buffer);
      CHECK(after->vertex_buffer != old_vb);
      CHECK(after->index_buffer != old_ib);
      CHECK(after->vertex_count == 4u);
      CHECK(after->index_count == 6u);
      auto pt2 = uploader->Submit(dev, std::move(*enc2));
      REQUIRE(pt2.has_value());
      REQUIRE(dev.Wait(*pt2).has_value());
      scene.DestroyAll(dev);
    }
  }

  TEST_CASE("GetBufferLastUse returns WholeSize while pinned even with interleaved encoder") {
    auto dev_res = mosaic::rhi::RhiDevice::Create({});
    if (!dev_res) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
      REQUIRE_MESSAGE(dev_res.has_value(),
                      "Null RHI RhiDevice::Create failed: ", dev_res.error().message);
#else
      MESSAGE("Skipping: no RHI device: ", dev_res.error().message);
      return;
#endif
    }
    auto &dev = **dev_res;
    auto buf = dev.CreateBuffer({.size = 256u,
                                 .usage = mosaic::rhi::BufferUsage::Storage,
                                 .memory = mosaic::rhi::MemoryAccess::Upload});
    REQUIRE(buf.has_value());

    auto enc1 = dev.BeginCommands(mosaic::rhi::QueueType::Graphics);
    REQUIRE(enc1.has_value());
    REQUIRE(enc1->UseResource(*buf).has_value());

    const auto while_pinned = dev.GetBufferLastUse(*buf);
    REQUIRE(while_pinned.has_value());
    CHECK((*while_pinned)[0] == mosaic::rhi::WholeSize);

    /* Interleaved encoder submits and completes while enc1 still pins buf. */
    auto enc2 = dev.BeginCommands(mosaic::rhi::QueueType::Graphics);
    REQUIRE(enc2.has_value());
    auto pt2 = dev.Submit(std::move(*enc2));
    REQUIRE(pt2.has_value());
    REQUIRE(dev.Wait(*pt2).has_value());

    const auto still_pinned = dev.GetBufferLastUse(*buf);
    REQUIRE(still_pinned.has_value());
    CHECK((*still_pinned)[0] == mosaic::rhi::WholeSize);

    auto pt1 = dev.Submit(std::move(*enc1));
    REQUIRE(pt1.has_value());
    REQUIRE(dev.Wait(*pt1).has_value());

    const auto after_submit = dev.GetBufferLastUse(*buf);
    REQUIRE(after_submit.has_value());
    CHECK((*after_submit)[0] > 0u);
    CHECK((*after_submit)[0] != mosaic::rhi::WholeSize);
    CHECK(dev.Destroy(*buf).has_value());
  }

  TEST_CASE(
      "GpuScene SubmitInstanced stores batches, ignores empty spans, and clears on ClearQueue") {
    static_assert(sizeof(mosaic::gfx_3d::GpuInstanceData) == 144u);
    const auto skinned = mosaic::gfx_3d::MakeGpuInstance({.prev_skinned_vb_slot = 9u}, 3u);
    CHECK(skinned.object_index == 3u);
    CHECK(skinned.prev_skinned_vb_slot == 9u);
    CHECK(skinned.vertex_stream_slot == 0u);
    static_assert(sizeof(mosaic::gfx_3d::GpuVertexStreamDesc) == 16u);

    mosaic::gfx_3d::GpuScene scene;
    const auto mesh =
        scene.RegisterExternalMesh({.vertex_buffer = mosaic::rhi::BufferHandle::FromBits(0x11u),
                                    .index_buffer = mosaic::rhi::BufferHandle::FromBits(0x22u),
                                    .vertex_count = 3u,
                                    .index_count = 3u,
                                    .vertex_buffer_slot = 7u,
                                    .owns_buffers = false});
    REQUIRE(mesh.has_value());
    const auto mat = scene.CreateMaterial({});
    REQUIRE(mat.has_value());

    /* Empty transforms span is ignored cleanly. */
    scene.SubmitInstanced(*mesh, *mat, {});
    CHECK(scene.InstancedBatches().empty());

    const std::array<glm::mat4, 3> xforms = {
        glm::translate(glm::mat4{1.0f}, glm::vec3{0.0f, 0.0f, 0.0f}),
        glm::translate(glm::mat4{1.0f}, glm::vec3{2.0f, 0.0f, 0.0f}),
        glm::translate(glm::mat4{1.0f}, glm::vec3{4.0f, 0.0f, 0.0f}),
    };
    scene.SubmitInstanced(*mesh, *mat, xforms, {}, 0x3u, true);
    REQUIRE(scene.InstancedBatches().size() == 1u);
    CHECK(scene.InstancedBatches()[0].transforms.size() == 3u);
    CHECK(scene.InstancedBatches()[0].layer_mask == 0x3u);
    CHECK(scene.InstancedBatches()[0].casts_shadow);

    scene.ClearQueue();
    CHECK(scene.InstancedBatches().empty());
  }

#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
  TEST_CASE("Unified mega-buffer collapses GPU-driven draws and 4-cascade indirect CSM") {
    auto dev_res = mosaic::rhi::RhiDevice::Create({});
    if (!dev_res) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
      REQUIRE_MESSAGE(dev_res.has_value(),
                      "Null RHI RhiDevice::Create failed: ", dev_res.error().message);
#else
      MESSAGE("Skipping: no RHI device: ", dev_res.error().message);
      return;
#endif
    }
    auto &dev = **dev_res;

    const mosaic::test::StubShaders shaders;
    auto cull_res = mosaic::gfx_3d::GpuCullPass::Create(dev, shaders.Get(), {.max_commands = 64u});
    REQUIRE(cull_res.has_value());
    auto &cull = *cull_res;
    auto shadow_cull_res =
        mosaic::gfx_3d::GpuCullPass::Create(dev, shaders.Get(), {.max_commands = 64u});
    REQUIRE(shadow_cull_res.has_value());
    auto &shadow_cull = *shadow_cull_res;
    auto shadow_res =
        mosaic::gfx_3d::CascadeShadowPass::Create(dev, shaders.Get(), {.cascade_resolution = 512u});
    REQUIRE(shadow_res.has_value());

    mosaic::gfx_3d::GpuScene scene;
    REQUIRE(scene.EnableMegaBuffer(dev).has_value());

    auto make_box = [](f32 half_ext) {
      mosaic::assets::LoadedMesh m;
      m.vertices = {
          {.px = -half_ext, .py = -half_ext, .pz = -half_ext},
          {.px = half_ext, .py = -half_ext, .pz = -half_ext},
          {.px = half_ext, .py = half_ext, .pz = half_ext},
      };
      m.indices = {0u, 1u, 2u};
      return m;
    };

    auto m1 = scene.UploadMesh(dev, make_box(1.0f));
    auto m2 = scene.UploadMesh(dev, make_box(2.0f));
    auto m3 = scene.UploadMesh(dev, make_box(3.0f));
    REQUIRE(m1.has_value());
    REQUIRE(m2.has_value());
    REQUIRE(m3.has_value());

    auto mat = scene.CreateMaterial(mosaic::gfx_3d::GpuMaterial{});
    REQUIRE(mat.has_value());

    scene.Submit({.model = glm::mat4{1.0f}, .mesh = *m1, .material = *mat});
    scene.Submit({.model = glm::translate(glm::mat4{1.0f}, glm::vec3{5.0f, 0.0f, -6.0f}),
                  .mesh = *m2,
                  .material = *mat});
    scene.Submit({.model = glm::translate(glm::mat4{1.0f}, glm::vec3{-4.0f, 0.0f, -8.0f}),
                  .mesh = *m3,
                  .material = *mat});
    auto glow = scene.CreateMaterial({.blend_mode = mosaic::gfx::MaterialBlendMode::Additive});
    REQUIRE(glow.has_value());
    scene.Submit({.model = glm::mat4{1.0f}, .mesh = *m1, .material = *glow});

    mosaic::gfx::RenderContext ctx;
    REQUIRE(ctx.Initialize(dev, {.width = 64u, .height = 64u, .create_swapchain = false}));
    auto frame = ctx.BeginFrame(dev);
    REQUIRE(frame.has_value());

    /* Main camera GPU-driven cull collapses the 3 distinct opaque meshes into 1 bucket. */
    const glm::mat4 view = glm::lookAt(glm::vec3{0.0f, 2.0f, 5.0f}, glm::vec3{0.0f, 0.0f, -5.0f},
                                       glm::vec3{0.0f, 1.0f, 0.0f});
    const glm::mat4 proj =
        mosaic::gfx_3d::ReverseZPerspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 200.0f);
    const auto cascades = mosaic::gfx_3d::ComputeCascadeMatrices(
        view, glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 100.0f, glm::vec3{0.3f, -1.0f, 0.2f}, 512u);
    u32 submitted = 0u;
    mosaic::gfx_3d::GpuScene::FrameStats shadow_stats{};
    const auto indirect = cull.AddToGraph(*frame, {.scene = &scene,
                                                   .view_proj = proj * view,
                                                   .camera_pos = {0.0f, 2.0f, 5.0f},
                                                   .fovy_rad = glm::radians(60.0f),
                                                   .out_submitted = &submitted});
    CHECK(indirect.IsValid());
    const auto atlas = shadow_res->AddToGraph(
        *frame,
        {.scene = &scene, .cascades = cascades, .cull = &shadow_cull, .out_stats = &shadow_stats});
    CHECK(atlas.IsValid());
    /* A pass whose output nothing reads is culled from the graph. */
    frame->AddPass("Consume")
        .ReadBuffer(indirect, mosaic::rhi::PipelineStage::VertexShader)
        .Read(atlas, mosaic::rhi::ImageLayout::ShaderReadOnly,
              mosaic::rhi::PipelineStage::FragmentShader)
        .SideEffect(true)
        .Execute([](mosaic::gfx::RenderPassCtx &) -> mosaic::VoidResult { return {}; });
    REQUIRE(ctx.EndFrame(dev, *frame));

    CHECK(submitted == 4u);
    /* Additive draws after the opaques with its own pipeline, and casts no shadow. */
    REQUIRE(cull.TransparentBuckets().size() == 1u);
    CHECK(cull.TransparentBuckets()[0].pipeline_variant == 5u);
    REQUIRE(cull.OpaqueBuckets().size() == 1u);
    CHECK(cull.OpaqueBuckets()[0].max_draws == 3u);
    CHECK(cull.OpaqueBuckets()[0].vertex_buffer == scene.MegaVertexBuffer().handle);
    CHECK(cull.OpaqueBuckets()[0].index_buffer == scene.MegaIndexBuffer().handle);

    /* 4-cascade shadow culling produces 1 compacted bucket per cascade (4 draws total). */
    CHECK(shadow_cull.HasCascadeDraws());
    for (u32 c = 0u; c < 4u; ++c) {
      REQUIRE(shadow_cull.CascadeBuckets()[c].size() == 1u);
      CHECK(shadow_cull.CascadeBuckets()[c][0].max_draws == 3u);
      CHECK(shadow_cull.CascadeBuckets()[c][0].draw_count_index == c);
      CHECK(shadow_cull.CascadeBuckets()[c][0].indirect_base == c * 3u);
    }
    ctx.Destroy(dev);
  }
#endif

} /* TEST_SUITE("GpuScene") */
