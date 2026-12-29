#include <doctest.h>

#include <array>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <system_error>
#include <type_traits>
#include <utility>

#include <glm/gtc/matrix_transform.hpp>

#include <mosaic/gfx_3d/forward_3d_pipeline.hpp>
#include <mosaic/gfx_3d/depth_convention.hpp>
#include <mosaic/gfx/shader_hot_reload.hpp>
#include <mosaic/platform/filesystem.hpp>
#include <mosaic/platform/process.hpp>
#include <mosaic/rhi/rhi_device.hpp>

#include "test_stub_shaders.hpp"

#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL

namespace {

using namespace mosaic;
using namespace mosaic::gfx;
using namespace mosaic::gfx_3d;

static_assert(!std::is_copy_constructible_v<Forward3DPipeline>);
static_assert(std::is_nothrow_move_constructible_v<Forward3DPipeline>);
static_assert(std::is_nothrow_move_assignable_v<Forward3DPipeline>);

struct Rig {
  std::unique_ptr<rhi::RhiDevice> device;
  RenderContext ctx;
  test::StubShaders shaders;
  GpuScene scene;

  Rig() {
    auto created = rhi::RhiDevice::Create({});
    REQUIRE(created.has_value());
    device = std::move(*created);
    REQUIRE(ctx.Initialize(*device, {.width = 128u, .height = 72u, .create_swapchain = false}));
    assets::LoadedMesh mesh{};
    mesh.vertices = {{.px = 0.0f, .py = 0.0f, .pz = -5.0f, .ny = 1.0f},
                     {.px = 1.0f, .py = 0.0f, .pz = -5.0f, .ny = 1.0f},
                     {.px = 0.0f, .py = 1.0f, .pz = -5.0f, .ny = 1.0f}};
    mesh.indices = {0u, 1u, 2u};
    const auto mesh_res = scene.UploadMesh(*device, mesh);
    const auto material_res = scene.CreateMaterial({});
    REQUIRE(mesh_res.has_value());
    REQUIRE(material_res.has_value());
    scene.Submit({.mesh = *mesh_res, .material = *material_res});
  }

  Rig(const Rig &) = delete;
  Rig &operator=(const Rig &) = delete;

  ~Rig() {
    ctx.WaitIdle(*device);
    scene.DestroyAll(*device);
    ctx.Destroy(*device);
  }

  Forward3DFrameInput Input() const {
    Forward3DFrameInput in{};
    in.scene = &scene;
    in.camera.view =
        glm::lookAt(glm::vec3{0.0f}, glm::vec3{0.0f, 0.0f, -1.0f}, glm::vec3{0.0f, 1.0f, 0.0f});
    in.camera.proj =
        ReverseZPerspective(in.camera.fovy_rad, 16.0f / 9.0f, in.camera.near_z, in.camera.far_z);
    return in;
  }

  /* Runs one frame into an offscreen output and returns the executed pass names in order. */
  std::string Run(Forward3DPipeline &pipeline, Forward3DFrameInput in) {
    auto frame = ctx.BeginFrame(*device);
    REQUIRE(frame.has_value());
    in.output = frame->Target("Output", rhi::Format::B8G8R8A8_UNORM_SRGB);
    const auto out = pipeline.AddToGraph(*frame, in);
    REQUIRE_MESSAGE(out.has_value(), (out.has_value() ? "" : out.error().message));
    CHECK(out->id == in.output.id);
    frame->AddPass("Present")
        .Read(*out, rhi::ImageLayout::ShaderReadOnly, rhi::PipelineStage::FragmentShader)
        .SideEffect(true)
        .Execute([](RenderPassCtx &) -> VoidResult { return {}; });
    const auto ended = ctx.EndFrame(*device, *frame);
    REQUIRE_MESSAGE(ended.has_value(), (ended.has_value() ? "" : ended.error().message));
    CHECK(ctx.LastFrameGraph().Compiled().culled_pass_indices.empty());
    return ctx.LastFrameGraph().DumpGraphOneLine();
  }
};

Result<Forward3DPipeline> Make(Rig &rig, const Forward3DConfig &cfg = {}) {
  return Forward3DPipeline::Create(*rig.device, rig.shaders.Get(), cfg);
}

bool Has(const std::string &passes, const char *name) {
  return passes.find(std::string(name) + "[") != std::string::npos;
}

bool Before(const std::string &passes, const char *first, const char *second) {
  const auto a = passes.find(std::string(first) + "[");
  const auto b = passes.find(std::string(second) + "[");
  return a != std::string::npos && b != std::string::npos && a < b;
}

constexpr Forward3DConfig kMinimal{.shadows = false,
                                   .clustered_lights = false,
                                   .gpu_culling = false,
                                   .ssao = false,
                                   .hdr_post = false,
                                   .sky = false,
                                   .debug_draw = false,
                                   .hud = false};

} /* namespace */

TEST_SUITE("Forward3DPipeline") {

  TEST_CASE("Everything enabled wires the passes in order, across resizes") {
    Rig rig;
    auto created = Make(rig);
    REQUIRE(created.has_value());
    Forward3DPipeline pipeline = std::move(*created);
    CHECK(pipeline.IsValid());

    for (const auto &size : {std::pair{128u, 72u}, std::pair{256u, 144u}, std::pair{64u, 64u}}) {
      REQUIRE(rig.ctx.Resize(*rig.device, size.first, size.second));
      for (int i = 0; i < 3; ++i) {
        pipeline.Debug().Clear();
        pipeline.Debug().AddLine({0.0f, 0.0f, -2.0f}, {1.0f, 0.0f, -2.0f}, glm::vec4{1.0f});
        pipeline.Hud().Clear();
        pipeline.Hud().DrawRect(1.0f, 1.0f, 8.0f, 8.0f, glm::vec4{1.0f});
        const std::string passes = rig.Run(pipeline, rig.Input());
        CHECK(Before(passes, "ClusteredLighting", "ForwardPBR"));
        CHECK(Before(passes, "GpuCull", "DepthVelocityPrePass"));
        CHECK(Before(passes, "ShadowCsmCull", "ShadowCSM"));
        CHECK(Before(passes, "ShadowCSM", "ForwardPBR"));
        CHECK(Before(passes, "DepthVelocityPrePass", "HzbBuild"));
        CHECK(Before(passes, "DepthVelocityPrePass", "SsaoPreForward"));
        CHECK(Before(passes, "SsaoPreForward", "ForwardPBR"));
        CHECK(Before(passes, "ForwardPBR", "SkyDome"));
        CHECK(Before(passes, "SkyDome", "DebugDraw"));
        CHECK(Before(passes, "DebugDraw", "HdrPostProcess"));
        CHECK(Before(passes, "HdrPostProcess", "HudOverlay"));
        CHECK(pipeline.Stats().cull_submitted == 1u);
        CHECK(pipeline.Stats().ObjectsSubmitted() == 1u);
        CHECK(pipeline.Stats().shadow_cascades == 4u);
      }
    }

    Forward3DPipeline moved = std::move(pipeline);
    CHECK_FALSE(pipeline.IsValid());
    CHECK(moved.IsValid());
    CHECK(Has(rig.Run(moved, rig.Input()), "ForwardPBR"));
    moved.Destroy();
    CHECK_FALSE(moved.IsValid());
    moved.Destroy();
    CHECK(moved.Pbr() == nullptr);
  }

  TEST_CASE("Disabled features create nothing and add no passes") {
    Rig rig;
    const test::StubShaders only_pbr{"forward_pbr"};
    auto created = Forward3DPipeline::Create(*rig.device, only_pbr.Get(), kMinimal);
    REQUIRE(created.has_value());
    Forward3DPipeline &pipeline = *created;
    CHECK(pipeline.Sky() == nullptr);
    CHECK(pipeline.Shadows() == nullptr);
    CHECK(pipeline.Clustered() == nullptr);
    CHECK(pipeline.Cull() == nullptr);
    CHECK(pipeline.Ssao() == nullptr);
    CHECK(pipeline.Post() == nullptr);

    pipeline.Hud().DrawRect(1.0f, 1.0f, 8.0f, 8.0f, glm::vec4{1.0f});
    pipeline.Debug().AddLine({0.0f, 0.0f, -2.0f}, {1.0f, 0.0f, -2.0f}, glm::vec4{1.0f});
    const std::string passes = rig.Run(pipeline, rig.Input());
    CHECK(Has(passes, "ForwardPBR"));
    for (const char *name :
         {"ClusteredLighting", "GpuCull", "ShadowCSM", "DepthVelocityPrePass", "HzbBuild",
          "SsaoPreForward", "SkyDome", "DebugDraw", "HdrPostProcess", "HudOverlay"}) {
      CHECK_FALSE(Has(passes, name));
    }
    CHECK(pipeline.Stats().forward.draw_calls == 1u);
  }

  TEST_CASE("Sky and HUD without post, as in a minimal game") {
    Rig rig;
    const test::StubShaders only{"forward_pbr", "sky_dome", "ui_quad"};
    Forward3DConfig cfg = kMinimal;
    cfg.sky = true;
    cfg.hud = true;
    auto created = Forward3DPipeline::Create(*rig.device, only.Get(), cfg);
    REQUIRE(created.has_value());
    created->Hud().DrawRect(1.0f, 1.0f, 8.0f, 8.0f, glm::vec4{1.0f});
    const std::string passes = rig.Run(*created, rig.Input());
    CHECK(Before(passes, "ForwardPBR", "SkyDome"));
    CHECK(Before(passes, "SkyDome", "HudOverlay"));
  }

  TEST_CASE("HDR post without culling, and culling without ssao") {
    Rig rig;
    Forward3DConfig cfg{};
    cfg.gpu_culling = false;
    cfg.ssao = false;
    auto no_cull = Make(rig, cfg);
    REQUIRE(no_cull.has_value());
    std::string passes = rig.Run(*no_cull, rig.Input());
    CHECK_FALSE(Has(passes, "DepthVelocityPrePass"));
    CHECK(Has(passes, "HdrPostProcess"));
    CHECK(no_cull->Stats().ObjectsSubmitted() == 1u);

    cfg.gpu_culling = true;
    auto no_ssao = Make(rig, cfg);
    REQUIRE(no_ssao.has_value());
    passes = rig.Run(*no_ssao, rig.Input());
    CHECK(Has(passes, "HzbBuild"));
    CHECK_FALSE(Has(passes, "SsaoPreForward"));
  }

  TEST_CASE("Invalid configurations and inputs are errors") {
    Rig rig;
    Forward3DConfig cfg{};
    cfg.gpu_culling = false;
    CHECK_FALSE(Make(rig, cfg).has_value());

    const test::StubShaders nothing{"none"};
    CHECK_FALSE(Forward3DPipeline::Create(*rig.device, nothing.Get()).has_value());

    Forward3DPipeline empty;
    auto pipeline = Make(rig);
    REQUIRE(pipeline.has_value());
    auto frame = rig.ctx.BeginFrame(*rig.device);
    REQUIRE(frame.has_value());
    CHECK_FALSE(empty.AddToGraph(*frame, rig.Input()).has_value());
    CHECK_FALSE(pipeline->AddToGraph(*frame, {}).has_value());
    REQUIRE(rig.ctx.EndFrame(*rig.device, *frame).has_value());
  }

  TEST_CASE("Every anti-aliasing mode and per-frame toggle") {
    Rig rig;
    auto pipeline = Make(rig);
    REQUIRE(pipeline.has_value());

    for (const auto aa : {AntiAliasingMode::None, AntiAliasingMode::Fxaa, AntiAliasingMode::Taa,
                          AntiAliasingMode::Msaa4x, AntiAliasingMode::Taa}) {
      Forward3DFrameInput in = rig.Input();
      in.aa_mode = aa;
      CHECK(Has(rig.Run(*pipeline, in), "HdrPostProcess"));
    }

    Forward3DFrameInput off = rig.Input();
    off.shadows = false;
    off.clustered_lights = false;
    off.gpu_culling = false;
    off.ssao = false;
    off.sky = false;
    off.hud = false;
    off.post.bloom_enabled = false;
    pipeline->Hud().DrawRect(1.0f, 1.0f, 8.0f, 8.0f, glm::vec4{1.0f});
    std::string passes = rig.Run(*pipeline, off);
    CHECK_FALSE(Has(passes, "ShadowCSM"));
    CHECK_FALSE(Has(passes, "GpuCull"));
    CHECK_FALSE(Has(passes, "SkyDome"));
    CHECK_FALSE(Has(passes, "HudOverlay"));
    CHECK(pipeline->Stats().shadow_cascades == 0u);

    /* A sun below the intensity floor casts no shadows. */
    Forward3DFrameInput night = rig.Input();
    night.sun.intensity = 0.0f;
    CHECK_FALSE(Has(rig.Run(*pipeline, night), "ShadowCSM"));

    Forward3DFrameInput cut = rig.Input();
    cut.reset_history = true;
    CHECK(Has(rig.Run(*pipeline, cut), "ForwardPBR"));

    /* MSAA 4x without SSAO skips the pre-pass and builds HZB from resolved depth. */
    Forward3DFrameInput msaa_no_ssao = rig.Input();
    msaa_no_ssao.aa_mode = AntiAliasingMode::Msaa4x;
    msaa_no_ssao.ssao = false;
    const std::string msaa_passes = rig.Run(*pipeline, msaa_no_ssao);
    CHECK_FALSE(Has(msaa_passes, "DepthVelocityPrePass"));
    CHECK(Before(msaa_passes, "ForwardPBR", "HzbBuild"));
  }

  TEST_CASE("Hooks add passes before post and before the HUD") {
    Rig rig;
    auto pipeline = Make(rig);
    REQUIRE(pipeline.has_value());
    Forward3DFrameInput in = rig.Input();
    const auto overlay = [](const char *name) {
      return [name](FrameBuilder &frame, const Forward3DTargets &targets) {
        const GraphHandle target =
            std::string_view(name) == "BeforePost" ? targets.color : targets.output;
        frame.AddPass(name)
            .Write(target, rhi::ImageLayout::ColorAttachment, rhi::PipelineStage::ColorOutput)
            .Execute([](RenderPassCtx &) -> VoidResult { return {}; });
      };
    };
    in.before_post = overlay("BeforePost");
    in.before_hud = overlay("BeforeHud");
    bool edited = false;
    in.edit_uniforms = [&edited](FrameUniforms &) { edited = true; };
    pipeline->Hud().DrawRect(1.0f, 1.0f, 8.0f, 8.0f, glm::vec4{1.0f});
    const std::string passes = rig.Run(*pipeline, in);
    CHECK(edited);
    CHECK(Before(passes, "SkyDome", "BeforePost"));
    CHECK(Before(passes, "BeforePost", "HdrPostProcess"));
    CHECK(Before(passes, "HdrPostProcess", "BeforeHud"));
    CHECK(Before(passes, "BeforeHud", "HudOverlay"));
  }

  TEST_CASE("Pipelines with different prefixes share a frame at their own sizes") {
    Rig rig;
    auto left = Make(rig);
    auto right = Make(rig);
    REQUIRE(left.has_value());
    REQUIRE(right.has_value());

    std::string sizes;
    const auto build = [&](const char *left_prefix, const char *right_prefix) {
      auto frame = rig.ctx.BeginFrame(*rig.device);
      REQUIRE(frame.has_value());
      sizes.clear();
      const auto view = [&](Forward3DPipeline &pipeline, const char *prefix, const char *target,
                            u32 width, u32 height) {
        Forward3DFrameInput in = rig.Input();
        in.output = frame->Target(target, rhi::Format::R8G8B8A8_UNORM, width, height);
        in.target_prefix = prefix;
        in.before_post = [&sizes](FrameBuilder &builder, const Forward3DTargets &targets) {
          const auto [color_width, color_height] = builder.Extent(targets.color);
          CHECK(builder.Extent(targets.depth) == std::array{color_width, color_height});
          builder.AddPass("Outline")
              .Write(targets.color)
              .Read(targets.depth)
              .After(targets.last_scene_pass)
              .Execute([targets, color_width, color_height](RenderPassCtx &ctx) -> VoidResult {
                CHECK(ctx.width == color_width);
                CHECK(ctx.height == color_height);
                CHECK(ctx.Texture(targets.color));
                CHECK(ctx.Texture(targets.depth));
                return {};
              });
          sizes += std::to_string(color_width) + "x" + std::to_string(color_height) + " ";
        };
        REQUIRE(pipeline.AddToGraph(*frame, in).has_value());
        CHECK(frame->Width() == 128u);
        frame->AddPass(std::string("Show") + target)
            .Read(in.output)
            .SideEffect()
            .Execute([](RenderPassCtx &) -> VoidResult { return {}; });
      };
      view(*left, left_prefix, "Left", 640u, 360u);
      view(*right, right_prefix, "Right", 320u, 240u);
      return rig.ctx.EndFrame(*rig.device, *frame);
    };

    for (int i = 0; i < 3; ++i) {
      const auto ended = build("vp0_", "vp1_");
      REQUIRE_MESSAGE(ended.has_value(), (ended.has_value() ? "" : ended.error().message));
      CHECK(sizes == "640x360 320x240 ");
      const std::string passes = rig.ctx.LastFrameGraph().DumpGraphOneLine();
      for (const char *name : {"vp0_ForwardPBR", "vp1_ForwardPBR", "vp0_ShadowCSM", "vp1_ShadowCSM",
                               "vp0_HdrPostProcess", "vp1_HdrPostProcess"})
        CHECK_MESSAGE(Has(passes, name), name);
      CHECK(Before(passes, "vp1_SkyDome", "vp1_Outline"));
      CHECK(Before(passes, "vp1_Outline", "vp1_HdrPostProcess"));
    }
    CHECK_FALSE(build("same_", "same_").has_value());
  }

  TEST_CASE("RenderFrame records a frame, skips an empty one and passes errors on") {
    Rig rig;
    u32 recorded = 0u;
    const auto record = [&recorded](FrameBuilder &frame) -> VoidResult {
      ++recorded;
      frame.AddPass("Clear").SideEffect().Execute([](RenderPassCtx &) -> VoidResult { return {}; });
      return {};
    };
    const u64 before = rig.ctx.FrameIndex();
    REQUIRE(rig.ctx.RenderFrame(*rig.device, record).has_value());
    CHECK(recorded == 1u);
    CHECK(rig.ctx.FrameIndex() == before + 1u);

    const auto failed = rig.ctx.RenderFrame(*rig.device, [](FrameBuilder &) -> VoidResult {
      return std::unexpected(Error{ErrorCategory::InvalidArgument, "no camera"});
    });
    REQUIRE_FALSE(failed.has_value());
    CHECK(failed.error().message == "no camera");
    CHECK(rig.ctx.RenderFrame(*rig.device, record).has_value());

    REQUIRE(rig.ctx.Resize(*rig.device, 0u, 0u));
    CHECK(rig.ctx.RenderFrame(*rig.device, record).has_value());
    CHECK(recorded == 2u);
  }

  TEST_CASE("Failed and skipped frames leave the pipeline usable") {
    Rig rig;
    auto pipeline = Make(rig);
    REQUIRE(pipeline.has_value());

    for (int i = 0; i < 8; ++i) {
      auto frame = rig.ctx.BeginFrame(*rig.device);
      REQUIRE(frame.has_value());
      Forward3DFrameInput in = rig.Input();
      in.output = frame->Target("Output", rhi::Format::B8G8R8A8_UNORM_SRGB);
      REQUIRE(pipeline->AddToGraph(*frame, in).has_value());
      frame->Fail(Error{ErrorCategory::DeviceFailure, "dropped"});
      CHECK_FALSE(rig.ctx.EndFrame(*rig.device, *frame).has_value());
    }

    REQUIRE(rig.ctx.Resize(*rig.device, 0u, 0u));
    auto skipped = rig.ctx.BeginFrame(*rig.device);
    REQUIRE(skipped.has_value());
    const auto out = pipeline->AddToGraph(*skipped, rig.Input());
    REQUIRE(out.has_value());
    CHECK_FALSE(out->IsValid());
    REQUIRE(rig.ctx.EndFrame(*rig.device, *skipped).has_value());

    REQUIRE(rig.ctx.Resize(*rig.device, 128u, 72u));
    CHECK(Has(rig.Run(*pipeline, rig.Input()), "ForwardPBR"));
  }

  TEST_CASE("The main pass and both shadow paths draw the same LOD") {
    Rig rig;
    assets::LoadedMesh fine{};
    fine.vertices = {{.px = 0.0f, .py = 0.0f, .pz = 0.0f, .ny = 1.0f},
                     {.px = 1.0f, .py = 0.0f, .pz = 0.0f, .ny = 1.0f},
                     {.px = 0.0f, .py = 1.0f, .pz = 0.0f, .ny = 1.0f}};
    fine.indices = {0u, 1u, 2u, 0u, 2u, 1u};
    const auto fine_res = rig.scene.UploadMesh(*rig.device, fine);
    fine.indices.resize(3u);
    const auto coarse_res = rig.scene.UploadMesh(*rig.device, fine);
    REQUIRE(fine_res.has_value());
    REQUIRE(coarse_res.has_value());
    rig.scene.ClearQueue();
    rig.scene.Submit({.model = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -5.0f)),
                      .mesh = *fine_res,
                      .lods = {{{.mesh = *coarse_res}}},
                      .lod_count = 1u});

    Forward3DConfig cfg = kMinimal;
    cfg.shadows = true;
    auto pipeline = Make(rig, cfg);
    REQUIRE(pipeline.has_value());
    rig.Run(*pipeline, rig.Input());
    CHECK(pipeline->Stats().forward.triangles == 1u);
    CHECK(pipeline->Stats().shadow.draw_calls > 0u);
    CHECK(pipeline->Stats().shadow.triangles == pipeline->Stats().shadow.draw_calls);

    auto shadows = CascadeShadowPass::Create(*rig.device, rig.shaders.Get());
    auto cull = GpuCullPass::Create(*rig.device, rig.shaders.Get());
    REQUIRE(shadows.has_value());
    REQUIRE(cull.has_value());
    const Forward3DFrameInput in = rig.Input();
    GpuScene::FrameStats stats{};
    auto frame = rig.ctx.BeginFrame(*rig.device);
    REQUIRE(frame.has_value());
    const auto atlas = shadows->AddToGraph(
        *frame, {.scene = &rig.scene,
                 .cascades = ComputeCascadeMatrices(in.camera.view, in.camera.fovy_rad, 1.0f, 0.1f,
                                                    50.0f, {0.0f, -1.0f, 0.0f}),
                 .cull = &*cull,
                 .out_stats = &stats});
    frame->AddPass("Present")
        .Read(atlas, rhi::ImageLayout::ShaderReadOnly, rhi::PipelineStage::FragmentShader)
        .SideEffect(true)
        .Execute([](RenderPassCtx &) -> VoidResult { return {}; });
    REQUIRE(rig.ctx.EndFrame(*rig.device, *frame));
    CHECK(stats.draw_calls > 0u);
    CHECK(stats.triangles == stats.draw_calls);
    rig.ctx.WaitIdle(*rig.device);
  }

  TEST_CASE("Shader reload callbacks follow a rebuilt pipeline and survive its destruction") {
    Rig rig;
    const auto path = std::filesystem::temp_directory_path() / "mosaic_forward_3d_reload.frag.spv";
    const std::array<u32, 5> spirv = {0x07230203u, 0x00010500u, 0u, 1u, 0u};
    REQUIRE(platform::fs::WriteFile(path, std::as_bytes(std::span{spirv})).has_value());
    const std::string file(PathArg(std::filesystem::path(path).replace_extension()).Utf8());

    ShaderHotReloader reloader;
    Forward3DPipeline pipeline;
    {
      /* The subscription goes through the pipeline object, never to a pass it may replace. */
      const ShaderSubscription subscription =
          reloader.Subscribe(file, rhi::ShaderStage::Fragment, [&](const ShaderReloadEvent &event) {
            ForwardPbrPass *pbr = pipeline.Pbr();
            return pbr != nullptr &&
                   pbr->ReloadShader(*rig.device, event.stage, event.new_shader).has_value();
          });
      for (int build = 0; build < 2; ++build) {
        auto created = Make(rig, kMinimal);
        REQUIRE(created.has_value());
        pipeline = std::move(*created);
        (void)rig.Run(pipeline, rig.Input());
        const auto reloaded = reloader.ReloadFileNow(*rig.device, file);
        REQUIRE(reloaded.has_value());
        CHECK(*reloaded);
        CHECK(Has(rig.Run(pipeline, rig.Input()), "ForwardPBR"));
      }
      pipeline = Forward3DPipeline{};
      const auto declined = reloader.ReloadFileNow(*rig.device, file);
      REQUIRE(declined.has_value());
      CHECK_FALSE(*declined);
    }
    CHECK_FALSE(reloader.ReloadFileNow(*rig.device, file).has_value());
    std::error_code error;
    std::filesystem::remove(path, error);
  }

  TEST_CASE("DeviceCaps exposes shader_clip_distance and hoisted clip_plane seeds uniforms") {
    static_assert(sizeof(DepthVelocityFrameData) == 208u);
    Rig rig;
    CHECK(rig.device->GetCaps().shader_clip_distance);
    CHECK(Forward3DFrameInput{}.clip_plane == glm::vec4{0.0f});
    CHECK(DepthVelocityInput{}.clip_plane == glm::vec4{0.0f});

    auto pipeline = Make(rig);
    REQUIRE(pipeline.has_value());

    const glm::vec4 expected_plane{0.0f, 1.0f, 0.0f, -2.5f};
    glm::vec4 observed_plane{0.0f};
    Forward3DFrameInput in = rig.Input();
    in.clip_plane = expected_plane;
    in.edit_uniforms = [&](FrameUniforms &ubo) { observed_plane = ubo.clip_plane; };

    const auto passes = rig.Run(*pipeline, in);
    CHECK(observed_plane == expected_plane);
    CHECK(Has(passes, "DepthVelocityPrePass"));
    CHECK(Before(passes, "DepthVelocityPrePass", "ForwardPBR"));
  }

  TEST_CASE("Scene snapshot splits ForwardPBR around SkyDome and SceneSnapshot") {
    Rig rig;
    auto pipeline = Make(rig);
    REQUIRE(pipeline.has_value());

    bool color_valid = false;
    bool depth_valid = false;
    std::string_view last_pass{};
    Forward3DFrameInput in = rig.Input();
    in.capture_scene_snapshot = true;
    in.before_post = [&](FrameBuilder &frame, const Forward3DTargets &targets) {
      color_valid = targets.color_snapshot.IsValid();
      depth_valid = targets.depth_snapshot.IsValid();
      last_pass = targets.last_scene_pass;
      CHECK(frame.Extent(targets.color_snapshot) == frame.Extent(targets.color));
      CHECK(frame.Extent(targets.depth_snapshot) == frame.Extent(targets.depth));
    };

    const auto passes = rig.Run(*pipeline, in);
    CHECK(color_valid);
    CHECK(depth_valid);
    CHECK(last_pass == "ForwardPBRTransparent");
    CHECK(Before(passes, "ForwardPBR", "SkyDome"));
    CHECK(Before(passes, "SkyDome", "SceneSnapshot"));
    CHECK(Before(passes, "SceneSnapshot", "ForwardPBRTransparent"));
    CHECK(Before(passes, "ForwardPBRTransparent", "HdrPostProcess"));

    Forward3DFrameInput no_sky = rig.Input();
    no_sky.sky = false;
    no_sky.capture_scene_snapshot = true;
    const auto no_sky_passes = rig.Run(*pipeline, no_sky);
    CHECK(Before(no_sky_passes, "ForwardPBR", "SceneSnapshot"));
    CHECK(Before(no_sky_passes, "SceneSnapshot", "ForwardPBRTransparent"));
  }

  TEST_CASE("Scene snapshot adds nothing when disabled or without HDR") {
    Rig rig;
    {
      auto pipeline = Make(rig);
      REQUIRE(pipeline.has_value());
      bool color_valid = true;
      bool depth_valid = true;
      Forward3DFrameInput in = rig.Input();
      in.capture_scene_snapshot = false;
      in.before_post = [&](FrameBuilder &, const Forward3DTargets &targets) {
        color_valid = targets.color_snapshot.IsValid();
        depth_valid = targets.depth_snapshot.IsValid();
      };
      const auto passes = rig.Run(*pipeline, in);
      CHECK_FALSE(color_valid);
      CHECK_FALSE(depth_valid);
      CHECK_FALSE(Has(passes, "SceneSnapshot"));
      CHECK_FALSE(Has(passes, "ForwardPBRTransparent"));
    }
    {
      Forward3DConfig cfg = kMinimal;
      cfg.sky = true;
      auto pipeline = Make(rig, cfg);
      REQUIRE(pipeline.has_value());
      bool color_valid = true;
      bool depth_valid = true;
      Forward3DFrameInput in = rig.Input();
      in.capture_scene_snapshot = true;
      in.before_post = [&](FrameBuilder &, const Forward3DTargets &targets) {
        color_valid = targets.color_snapshot.IsValid();
        depth_valid = targets.depth_snapshot.IsValid();
      };
      const auto passes = rig.Run(*pipeline, in);
      CHECK_FALSE(color_valid);
      CHECK_FALSE(depth_valid);
      CHECK_FALSE(Has(passes, "SceneSnapshot"));
      CHECK_FALSE(Has(passes, "ForwardPBRTransparent"));
    }
  }

} /* TEST_SUITE("Forward3DPipeline") */

#endif

#if defined(MOSAIC_TEST_HAS_SHADERS) && defined(MOSAIC_HAS_FILE_WATCHER)
TEST_CASE("Forward3DPipeline subscribes to every built-in shader and rebuilds after a reload") {
  using namespace mosaic;
  auto device = rhi::RhiDevice::Create({});
  if (!device) {
    MESSAGE("Skipping: ", device.error().message);
    return;
  }
  rhi::RhiDevice &dev = **device;
  const std::filesystem::path exe =
      PathFromUtf8<std::filesystem::path>(platform::GetExecutablePath());
  const std::filesystem::path shaders = exe.parent_path() / "content/engine/assets/shaders";
  Assets assets;
  REQUIRE(assets.MountEngineDefaults(platform::GetExecutablePath()).has_value());

  gfx::ShaderHotReloader reloader;
  REQUIRE(reloader.WatchDirectory(shaders).has_value());
  auto created = gfx_3d::Forward3DPipeline::Create(dev, assets,
                                                   {.enable_water = true,
                                                    .enable_decals = true,
                                                    .enable_outlines = true,
                                                    .enable_particles_3d = true});
  REQUIRE_MESSAGE(created.has_value(), (created ? "" : created.error().message));
  created->AttachHotReload(reloader);
  gfx_3d::Forward3DPipeline pipeline = std::move(*created);
  CHECK_FALSE(pipeline.ReloadChangedShaders(assets).value());

  const std::string extension(dev.GetCaps().shader_extension);
  u32 reloaded = 0u;
  for (const auto &entry : std::filesystem::directory_iterator(shaders)) {
    const std::string file = entry.path().filename().string();
    const bool other_module = file.starts_with("skinning.");
    const bool unsupported =
        file.starts_with("forward_pbr_tess.") && !dev.GetCaps().tessellation_shader;
    if (!file.ends_with(extension) || other_module || unsupported) {
      continue;
    }
    const auto accepted =
        reloader.ReloadFileNow(dev, file.substr(0u, file.size() - extension.size()));
    CHECK_MESSAGE(accepted.value_or(false), file);
    ++reloaded;
  }
  CHECK(reloaded > 30u);

  const auto rebuilt = pipeline.ReloadChangedShaders(assets);
  REQUIRE_MESSAGE(rebuilt.has_value(), (rebuilt ? "" : rebuilt.error().message));
  CHECK(*rebuilt);
  CHECK(pipeline.IsValid());
  CHECK_FALSE(pipeline.ReloadChangedShaders(assets).value());
  /* The subscriptions moved over to the rebuilt passes. */
  CHECK(reloader.ReloadFileNow(dev, "sky_dome.vertex").value_or(false));
  CHECK(pipeline.ReloadChangedShaders(assets).value_or(false));
  pipeline.Destroy();
  CHECK_FALSE(reloader.ReloadFileNow(dev, "sky_dome.vertex").has_value());
}
#endif
