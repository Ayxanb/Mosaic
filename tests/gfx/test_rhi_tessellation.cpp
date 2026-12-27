#include <doctest.h>

#include <array>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <vector>

#include <mosaic/gfx_3d/gpu_scene.hpp>
#include <mosaic/gfx_3d/post_process_pass.hpp>
#include <mosaic/gfx_3d/render_passes.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace {

using namespace mosaic;
using namespace mosaic::rhi;

/* Placeholder SPIR-V-shaped bytecode accepted by Null RHI shader creation. */
[[maybe_unused]] constexpr std::array<u32, 5> kDummySpirv = {0x07230203u, 0x00010300u, 0u, 1u, 0u};

struct TessFixture {
  std::unique_ptr<RhiDevice> device;
  ShaderHandle vs{};
  ShaderHandle hs{};
  ShaderHandle ds{};
  ShaderHandle ps{};
  ShaderHandle cs{};

  bool Init() {
#if !(defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL)
    return false;
#else
    auto dev = RhiDevice::Create({.presentation_window = {}, .validation = true});
    if (!dev)
      return false;
    device = std::move(*dev);
    const auto bytes = std::as_bytes(std::span<const u32>{kDummySpirv});
    auto r_vs = device->CreateShader({.stage = ShaderStage::Vertex, .bytecode = bytes});
    auto r_hs = device->CreateShader({.stage = ShaderStage::Hull, .bytecode = bytes});
    auto r_ds = device->CreateShader({.stage = ShaderStage::Domain, .bytecode = bytes});
    auto r_ps = device->CreateShader({.stage = ShaderStage::Fragment, .bytecode = bytes});
    auto r_cs = device->CreateShader({.stage = ShaderStage::Compute, .bytecode = bytes});
    if (!r_vs || !r_hs || !r_ds || !r_ps || !r_cs)
      return false;
    vs = *r_vs;
    hs = *r_hs;
    ds = *r_ds;
    ps = *r_ps;
    cs = *r_cs;
    return true;
#endif
  }

  ~TessFixture() {
    if (!device)
      return;
    if (vs)
      (void)device->Destroy(vs);
    if (hs)
      (void)device->Destroy(hs);
    if (ds)
      (void)device->Destroy(ds);
    if (ps)
      (void)device->Destroy(ps);
    if (cs)
      (void)device->Destroy(cs);
  }
};

TEST_CASE("RHI tessellation defaults and capabilities") {
  GraphicsPipelineDesc desc{};
  CHECK(!desc.hull);
  CHECK(!desc.domain);
  CHECK(desc.hull_entry == "hullMain");
  CHECK(desc.domain_entry == "domainMain");
  CHECK(desc.patch_control_points == 0u);

  auto dev = RhiDevice::Create({.presentation_window = {}, .validation = true});
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
  REQUIRE(dev.has_value());
#else
  if (!dev)
    return;
#endif
  const DeviceCaps caps = (*dev)->GetCaps();
  CHECK(caps.tessellation_shader);
  CHECK(caps.max_tessellation_patch_size >= 3u);
}

TEST_CASE("RHI tessellation shader creation and valid PATCHLIST pipeline") {
  TessFixture fx;
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
  REQUIRE(fx.Init());
#else
  if (!fx.Init())
    return;
#endif
  const std::array<Format, 1> color_formats{Format::R8G8B8A8_UNORM};
  GraphicsPipelineDesc desc{};
  desc.vertex = fx.vs;
  desc.hull = fx.hs;
  desc.domain = fx.ds;
  desc.fragment = fx.ps;
  desc.color_formats = color_formats;
  desc.topology = PrimitiveTopology::PATCHLIST;
  desc.patch_control_points = 3u;

  auto pso = fx.device->CreateGraphicsPipeline(desc);
  REQUIRE(pso.has_value());
  CHECK(fx.device->Destroy(*pso).has_value());

  /* Depth-only tessellated pipeline (VS + HS + DS without PS) also succeeds. */
  desc.fragment = {};
  desc.color_formats = {};
  desc.depth_format = Format::D32_FLOAT;
  auto depth_pso = fx.device->CreateGraphicsPipeline(desc);
  REQUIRE(depth_pso.has_value());
  CHECK(fx.device->Destroy(*depth_pso).has_value());
}

TEST_CASE("RHI tessellation rejects invalid PATCHLIST and stage combinations") {
  TessFixture fx;
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
  REQUIRE(fx.Init());
#else
  if (!fx.Init())
    return;
#endif
  const DeviceCaps caps = fx.device->GetCaps();
  const std::array<Format, 1> color_formats{Format::R8G8B8A8_UNORM};

  auto base_desc = [&]() {
    GraphicsPipelineDesc d{};
    d.vertex = fx.vs;
    d.hull = fx.hs;
    d.domain = fx.ds;
    d.fragment = fx.ps;
    d.color_formats = color_formats;
    d.topology = PrimitiveTopology::PATCHLIST;
    d.patch_control_points = 3u;
    return d;
  };

  SUBCASE("Reject PATCHLIST with missing hull shader") {
    auto d = base_desc();
    d.hull = {};
    CHECK_FALSE(fx.device->CreateGraphicsPipeline(d).has_value());
  }

  SUBCASE("Reject PATCHLIST with missing domain shader") {
    auto d = base_desc();
    d.domain = {};
    CHECK_FALSE(fx.device->CreateGraphicsPipeline(d).has_value());
  }

  SUBCASE("Reject PATCHLIST with zero patch_control_points") {
    auto d = base_desc();
    d.patch_control_points = 0u;
    CHECK_FALSE(fx.device->CreateGraphicsPipeline(d).has_value());
  }

  SUBCASE("Reject PATCHLIST with patch_control_points above device max") {
    auto d = base_desc();
    d.patch_control_points = caps.max_tessellation_patch_size + 1u;
    CHECK_FALSE(fx.device->CreateGraphicsPipeline(d).has_value());
  }

  SUBCASE("Reject hull/domain attached to non-PATCHLIST topology") {
    auto d = base_desc();
    d.topology = PrimitiveTopology::TRIANGLELIST;
    CHECK_FALSE(fx.device->CreateGraphicsPipeline(d).has_value());
  }

  SUBCASE("Reject patch_control_points > 0 on non-PATCHLIST topology") {
    GraphicsPipelineDesc d{};
    d.vertex = fx.vs;
    d.fragment = fx.ps;
    d.color_formats = color_formats;
    d.topology = PrimitiveTopology::TRIANGLELIST;
    d.patch_control_points = 3u;
    CHECK_FALSE(fx.device->CreateGraphicsPipeline(d).has_value());
  }

  SUBCASE("Reject wrong shader stage in hull slot") {
    auto d = base_desc();
    d.hull = fx.ds;
    CHECK_FALSE(fx.device->CreateGraphicsPipeline(d).has_value());
  }

  SUBCASE("Reject wrong shader stage in domain slot") {
    auto d = base_desc();
    d.domain = fx.cs;
    CHECK_FALSE(fx.device->CreateGraphicsPipeline(d).has_value());
  }
}

TEST_CASE("AntiAliasingMode, HdrPostProcessSettings, and GpuMaterial defaults") {
  using mosaic::gfx_3d::AntiAliasingMode;
  CHECK(static_cast<u8>(AntiAliasingMode::None) == 0u);
  CHECK(static_cast<u8>(AntiAliasingMode::Fxaa) == 1u);
  CHECK(static_cast<u8>(AntiAliasingMode::Taa) == 2u);
  CHECK(static_cast<u8>(AntiAliasingMode::Msaa4x) == 3u);

  const mosaic::gfx_3d::HdrPostProcessSettings post_cfg{};
  CHECK_FALSE(post_cfg.fxaa_enabled);
  CHECK(post_cfg.sharpen_strength == doctest::Approx(0.0f));
  CHECK(mosaic::gfx_3d::HdrPostProcessPass::kHdrFormat == Format::R11G11B10_FLOAT);
  CHECK(mosaic::gfx_3d::DepthVelocityInput{}.write_velocity);
  CHECK_FALSE(DeviceCaps{}.integrated_gpu);

  /* Opt-in POM must default to OFF (0.0f) in engine core. */
  const mosaic::gfx_3d::GpuMaterial mat{};
  CHECK(mat.parallax_scale == doctest::Approx(0.0f));
}

TEST_CASE("Cooked tessellation SPIR-V uses VertexOrderCw for UPPER_LEFT domain origin") {
  constexpr u32 kOpExecutionMode = 16u;
  constexpr u32 kVertexOrderCw = 21u;
  constexpr u32 kVertexOrderCcw = 22u;
  for (const char *name : {"forward_pbr_tess.hull.spv", "forward_pbr_tess.domain.spv"}) {
    const std::filesystem::path spv_path =
        std::filesystem::path("content/engine/assets/shaders") / name;
    std::ifstream in(spv_path, std::ios::binary | std::ios::ate);
    if (!in) {
      continue;
    }
    const auto size = static_cast<std::size_t>(in.tellg());
    if (size < 20u || (size % 4u) != 0u) {
      FAIL("Invalid SPIR-V size for ", spv_path.string());
    }
    std::vector<u32> words(size / 4u);
    in.seekg(0);
    in.read(reinterpret_cast<char *>(words.data()), static_cast<std::streamsize>(size));
    bool saw_cw = false;
    bool saw_ccw = false;
    for (std::size_t i = 5u; i < words.size();) {
      const u32 wc = words[i] >> 16u;
      const u32 op = words[i] & 0xFFFFu;
      if (wc == 0u || i + wc > words.size()) {
        break;
      }
      if (op == kOpExecutionMode && wc >= 3u) {
        if (words[i + 2u] == kVertexOrderCw)
          saw_cw = true;
        if (words[i + 2u] == kVertexOrderCcw)
          saw_ccw = true;
      }
      i += wc;
    }
    CHECK_MESSAGE(saw_cw, "Missing VertexOrderCw in ", spv_path.string());
    CHECK_FALSE_MESSAGE(saw_ccw, "Unexpected VertexOrderCcw in ", spv_path.string());
  }
}

TEST_CASE("RHI 4x MSAA textures, pipeline, and resolve attachment rendering") {
  TessFixture fx;
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
  REQUIRE(fx.Init());
#else
  if (!fx.Init())
    return;
#endif

  TextureDesc msaa_color_desc{};
  msaa_color_desc.format = Format::R16G16B16A16_FLOAT;
  msaa_color_desc.width = 64u;
  msaa_color_desc.height = 64u;
  msaa_color_desc.samples = 4u;
  msaa_color_desc.usage = TextureUsage::ColorAttachment;
  auto msaa_color = fx.device->CreateTexture(msaa_color_desc);
  REQUIRE(msaa_color.has_value());

  TextureDesc resolve_color_desc{};
  resolve_color_desc.format = Format::R16G16B16A16_FLOAT;
  resolve_color_desc.width = 64u;
  resolve_color_desc.height = 64u;
  resolve_color_desc.samples = 1u;
  resolve_color_desc.usage = TextureUsage::ColorAttachment | TextureUsage::Sampled;
  auto resolve_color = fx.device->CreateTexture(resolve_color_desc);
  REQUIRE(resolve_color.has_value());

  TextureDesc msaa_depth_desc{};
  msaa_depth_desc.format = Format::D32_FLOAT;
  msaa_depth_desc.width = 64u;
  msaa_depth_desc.height = 64u;
  msaa_depth_desc.samples = 4u;
  msaa_depth_desc.usage = TextureUsage::DepthStencilAttachment;
  auto msaa_depth = fx.device->CreateTexture(msaa_depth_desc);
  REQUIRE(msaa_depth.has_value());

  const std::array<Format, 1> color_formats{Format::R16G16B16A16_FLOAT};
  GraphicsPipelineDesc pso_desc{};
  pso_desc.vertex = fx.vs;
  pso_desc.fragment = fx.ps;
  pso_desc.color_formats = color_formats;
  pso_desc.depth_format = Format::D32_FLOAT;
  pso_desc.samples = 4u;
  auto msaa_pso = fx.device->CreateGraphicsPipeline(pso_desc);
  REQUIRE(msaa_pso.has_value());

  auto enc_res = fx.device->BeginCommands(QueueType::Graphics);
  REQUIRE(enc_res.has_value());
  CommandEncoder enc = std::move(*enc_res);

  const std::array<RenderingAttachment, 1> color_attachments = {{
      RenderingAttachment{
          .texture = *msaa_color,
          .layout = ImageLayout::ColorAttachment,
          .load = LoadOp::CLEAR,
          .store = StoreOp::DONT_CARE,
          .clear_color = {0.0f, 0.0f, 0.0f, 1.0f},
          .resolve_texture = *resolve_color,
          .resolve_layout = ImageLayout::ColorAttachment,
      },
  }};
  const RenderingAttachment depth_attachment{
      .texture = *msaa_depth,
      .layout = ImageLayout::DepthStencilAttachment,
      .load = LoadOp::CLEAR,
      .store = StoreOp::DONT_CARE,
      .clear_depth = 0.0f,
  };
  const RenderingDesc render_desc{
      .width = 64u,
      .height = 64u,
      .layers = 1u,
      .colors = color_attachments,
      .depth_stencil = &depth_attachment,
  };

  REQUIRE(enc.BeginRendering(render_desc).has_value());
  CHECK(enc.BindPipeline(*msaa_pso).has_value());
  CHECK(enc.EndRendering().has_value());
  CHECK(fx.device->Submit(std::move(enc), {}).has_value());

  CHECK(fx.device->Destroy(*msaa_pso).has_value());
  CHECK(fx.device->Destroy(*msaa_depth).has_value());
  CHECK(fx.device->Destroy(*resolve_color).has_value());
  CHECK(fx.device->Destroy(*msaa_color).has_value());
}

} /* namespace */
