#include <doctest.h>

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <mosaic/base/logging.hpp>
#include <mosaic/core/logging.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace {

using namespace mosaic;
using namespace mosaic::rhi;

/* Minimal valid SPIR-V 1.3 GLCompute shader with LocalSize(1, 1, 1) and no-op entry "main". */
constexpr std::array<u32, 35> kMinimalComputeSpirv = {
    0x07230203u, /* Magic */
    0x00010300u, /* Version 1.3 */
    0x00000000u, /* Generator */
    0x00000006u, /* Bound */
    0x00000000u, /* Schema */
    (2u << 16) | 17u,
    1u, /* OpCapability Shader */
    (3u << 16) | 14u,
    0u,
    1u, /* OpMemoryModel Logical GLSL450 */
    (5u << 16) | 15u,
    5u,
    4u,
    0x6E69616Du,
    0x00000000u, /* OpEntryPoint GLCompute %4 "main" */
    (6u << 16) | 16u,
    4u,
    17u,
    1u,
    1u,
    1u, /* OpExecutionMode %4 LocalSize 1 1 1 */
    (2u << 16) | 19u,
    2u, /* OpTypeVoid %2 */
    (3u << 16) | 33u,
    3u,
    2u, /* OpTypeFunction %3 %2 */
    (5u << 16) | 54u,
    2u,
    4u,
    0u,
    3u, /* OpFunction %2 None %3 */
    (2u << 16) | 248u,
    5u,                /* OpLabel %5 */
    (1u << 16) | 253u, /* OpReturn */
    (1u << 16) | 56u,  /* OpFunctionEnd */
};

/* Creates a headless RHI device. On Null RHI failure is fatal; on Vulkan RHI an
 * unavailable ICD emits an explicit stderr warning + doctest WARN_MESSAGE instead
 * of silently passing without trace. */
std::unique_ptr<RhiDevice> CreateHeadlessDeviceOrWarn(const char *test_name) {
  bool request_validation = true;
  if (const char *env = std::getenv("MOSAIC_RHI_VALIDATION")) {
    request_validation = std::strcmp(env, "0") != 0 && std::strcmp(env, "false") != 0;
  }
  auto dev_res = RhiDevice::Create({.presentation_window = {}, .validation = request_validation});
  if (!dev_res && request_validation) {
    dev_res = RhiDevice::Create({.presentation_window = {}, .validation = false});
  }
  if (!dev_res) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
    REQUIRE_MESSAGE(dev_res.has_value(), "Null RHI RhiDevice::Create failed in ", test_name, ": ",
                    dev_res.error().message);
#else
    std::fprintf(stderr,
                 "[WARN] %s: headless Vulkan device unavailable (no Vulkan 1.3+ ICD/device): %s\n",
                 test_name, dev_res.error().message.c_str());
    WARN_MESSAGE(false, test_name,
                 " skipped - headless Vulkan ICD/device unavailable: ", dev_res.error().message);
#endif
    return nullptr;
  }
  return std::move(*dev_res);
}

TEST_CASE("RHI FrontFace enum and GraphicsPipelineDesc defaults") {
  GraphicsPipelineDesc desc{};
  CHECK(desc.front_face == FrontFace::CounterClockwise);
  CHECK(FrontFace::CounterClockwise != FrontFace::Clockwise);
  desc.front_face = FrontFace::Clockwise;
  CHECK(desc.front_face == FrontFace::Clockwise);
}

TEST_CASE("RHI multi-backend portability defaults and contracts") {
  CHECK(kPortableMaxPushConstants == 128u);
  CHECK(MaxPushConstants == kPortableMaxPushConstants);

  const RenderingAttachment attachment{};
  CHECK(attachment.clear_depth == 0.0f);

  const MemoryRequirements mem_req{};
  CHECK(mem_req.heap_kind == HeapKind::GpuOnly);
  const TransientHeapDesc heap_desc{};
  CHECK(heap_desc.heap_kind == HeapKind::GpuOnly);

  const std::array<u32, 5> fake_spirv{0x07230203u, 0u, 0u, 0u, 0u};
  const ShaderDesc spirv_desc{.stage = ShaderStage::Vertex,
                              .bytecode = std::as_bytes(std::span<const u32>{fake_spirv})};
  CHECK(spirv_desc.format == ShaderBinaryFormat::Spirv);
  CHECK(spirv_desc.bytecode.size() == fake_spirv.size() * sizeof(u32));

  const std::array<std::byte, 4> fake_dxil{std::byte{0x44}, std::byte{0x58}, std::byte{0x42},
                                           std::byte{0x43}};
  const ShaderDesc dxil_desc{
      .stage = ShaderStage::Compute, .format = ShaderBinaryFormat::Dxil, .bytecode = fake_dxil};
  CHECK(dxil_desc.bytecode.size() == fake_dxil.size());
  CHECK(dxil_desc.bytecode.data() == fake_dxil.data());
}

TEST_CASE("RHI bindless slot invariants and descriptor allocation") {
  CHECK(rhi::BINDLESS_INVALID == 0);
  CHECK_FALSE(rhi::BindlessSlot::Invalid().IsValid());
  CHECK_FALSE(rhi::BindlessSlot{0}.IsValid());
  CHECK(rhi::BindlessSlot{1}.IsValid());

  auto device = CreateHeadlessDeviceOrWarn("bindless slot invariants");
  if (!device)
    return;
  auto &rhi = *device;

  auto sb0 = rhi.CreateBuffer({.size = 256u, .usage = BufferUsage::Storage});
  auto sb1 = rhi.CreateBuffer({.size = 256u, .usage = BufferUsage::Storage});
  auto ub0 = rhi.CreateBuffer({.size = 256u, .usage = BufferUsage::Uniform});
  auto tex_sampled = rhi.CreateTexture({.format = Format::R8G8B8A8_UNORM,
                                        .width = 8u,
                                        .height = 8u,
                                        .usage = TextureUsage::Sampled});
  auto tex_storage = rhi.CreateTexture({.format = Format::R8G8B8A8_UNORM,
                                        .width = 8u,
                                        .height = 8u,
                                        .usage = TextureUsage::Storage});
  auto samp0 = rhi.CreateSampler(SamplerDesc{});
  auto samp1 = rhi.CreateSampler(SamplerDesc{});
  REQUIRE(sb0.has_value());
  REQUIRE(sb1.has_value());
  REQUIRE(ub0.has_value());
  REQUIRE(tex_sampled.has_value());
  REQUIRE(tex_storage.has_value());
  REQUIRE(samp0.has_value());
  REQUIRE(samp1.has_value());

  const auto sb0_idx = rhi.GetBindlessIndex(*sb0, DescriptorTable::StorageBuffer);
  const auto sb1_idx = rhi.GetBindlessIndex(*sb1, DescriptorTable::StorageBuffer);
  const auto ub0_idx = rhi.GetBindlessIndex(*ub0, DescriptorTable::UniformBuffer);
  const auto tex_s_idx = rhi.GetBindlessIndex(*tex_sampled, DescriptorTable::SampledImage);
  const auto tex_u_idx = rhi.GetBindlessIndex(*tex_storage, DescriptorTable::StorageImage);
  const auto samp0_idx = rhi.GetBindlessIndex(*samp0, DescriptorTable::Sampler);
  const auto samp1_idx = rhi.GetBindlessIndex(*samp1, DescriptorTable::Sampler);

  REQUIRE(sb0_idx.has_value());
  REQUIRE(sb1_idx.has_value());
  REQUIRE(ub0_idx.has_value());
  REQUIRE(tex_s_idx.has_value());
  REQUIRE(tex_u_idx.has_value());
  REQUIRE(samp0_idx.has_value());
  REQUIRE(samp1_idx.has_value());

  /* Slot 0 is strictly reserved as BINDLESS_INVALID; all live descriptors must be > 0. */
  const u32 invalid_slot = static_cast<u32>(rhi::BINDLESS_INVALID);
  CHECK(*sb0_idx > invalid_slot);
  CHECK(*sb1_idx > invalid_slot);
  CHECK(*sb0_idx != *sb1_idx);
  CHECK(*ub0_idx > invalid_slot);
  CHECK(*tex_s_idx > invalid_slot);
  CHECK(*tex_u_idx > invalid_slot);
  CHECK(*samp0_idx > invalid_slot);
  CHECK(*samp1_idx > invalid_slot);
  CHECK(*samp0_idx != *samp1_idx);

  CHECK(rhi::BindlessSlot{static_cast<i32>(*sb0_idx)}.IsValid());
  CHECK(rhi::BindlessSlot{static_cast<i32>(*tex_s_idx)}.IsValid());
  CHECK(rhi::BindlessSlot{static_cast<i32>(*samp0_idx)}.IsValid());

  REQUIRE(rhi.Destroy(*sb0).has_value());
  REQUIRE(rhi.Destroy(*sb1).has_value());
  REQUIRE(rhi.Destroy(*ub0).has_value());
  REQUIRE(rhi.Destroy(*tex_sampled).has_value());
  REQUIRE(rhi.Destroy(*tex_storage).has_value());
  REQUIRE(rhi.Destroy(*samp0).has_value());
  REQUIRE(rhi.Destroy(*samp1).has_value());
  REQUIRE(rhi.CollectGarbage().has_value());
}

TEST_CASE("RHI headless device smoke test") {
  auto device = CreateHeadlessDeviceOrWarn("headless device smoke test");
  if (!device)
    return;

  auto &rhi = *device;
  const DeviceCaps caps = rhi.GetCaps();
  CHECK(caps.push_constant_bytes > 0u);
  CHECK(caps.push_constant_bytes <= MaxPushConstants);

  /* 1. Buffer upload -> GPU copy -> host readback. */
  constexpr u64 kCopyBytes = 256u;
  auto src_res = rhi.CreateBuffer(
      {.size = kCopyBytes, .usage = BufferUsage::TransferSource, .memory = MemoryAccess::Upload});
  REQUIRE(src_res.has_value());
  auto dst_res = rhi.CreateBuffer({.size = kCopyBytes,
                                   .usage = BufferUsage::TransferDestination,
                                   .memory = MemoryAccess::Readback});
  REQUIRE(dst_res.has_value());

  const BufferHandle src_buf = *src_res;
  const BufferHandle dst_buf = *dst_res;

  {
    auto mapped = rhi.MapBuffer(src_buf);
    REQUIRE(mapped.has_value());
    REQUIRE(mapped->size() >= kCopyBytes);
    std::memset(mapped->data(), 0x5A, static_cast<size_t>(kCopyBytes));
    REQUIRE(rhi.FlushMappedBuffer(src_buf, 0, kCopyBytes).has_value());
  }

  /* 2. Offscreen dynamic render pass execution + texture-to-buffer readback. */
  constexpr u32 kTexDim = 16u;
  constexpr u64 kTexBytes = static_cast<u64>(kTexDim) * kTexDim * 4u;
  auto rt_res = rhi.CreateTexture({.format = Format::R8G8B8A8_UNORM,
                                   .width = kTexDim,
                                   .height = kTexDim,
                                   .usage = TextureUsage::ColorAttachment |
                                            TextureUsage::TransferSource | TextureUsage::Sampled});
  REQUIRE(rt_res.has_value());
  const TextureHandle rt_tex = *rt_res;

  auto rt_readback_res = rhi.CreateBuffer({.size = kTexBytes,
                                           .usage = BufferUsage::TransferDestination,
                                           .memory = MemoryAccess::Readback});
  REQUIRE(rt_readback_res.has_value());
  const BufferHandle rt_readback = *rt_readback_res;

  auto enc_res = rhi.BeginCommands(QueueType::Graphics);
  REQUIRE(enc_res.has_value());
  auto enc = std::move(*enc_res);

  REQUIRE(enc.CopyBuffer(src_buf, dst_buf,
                         {.source_offset = 0u, .destination_offset = 0u, .size = kCopyBytes})
              .has_value());

  const TextureBarrier to_color{
      .texture = rt_tex,
      .before = {PipelineStage::None, AccessFlags::None},
      .after = {PipelineStage::ColorOutput, AccessFlags::ColorWrite},
      .old_layout = ImageLayout::Undefined,
      .new_layout = ImageLayout::ColorAttachment,
  };
  REQUIRE(enc.Barrier(to_color).has_value());

  const RenderingAttachment color_att{
      .texture = rt_tex,
      .layout = ImageLayout::ColorAttachment,
      .load = LoadOp::CLEAR,
      .store = StoreOp::STORE,
      .clear_color = {0.25f, 0.5f, 0.75f, 1.0f},
  };
  const std::array<RenderingAttachment, 1> colors{color_att};
  {
    auto scope = RenderScope::Begin(enc, {.width = kTexDim, .height = kTexDim, .colors = colors});
    REQUIRE(scope.has_value());
    REQUIRE(scope->End().has_value());
  }

  const TextureBarrier to_transfer_src{
      .texture = rt_tex,
      .before = {PipelineStage::ColorOutput, AccessFlags::ColorWrite},
      .after = {PipelineStage::Transfer, AccessFlags::TransferRead},
      .old_layout = ImageLayout::ColorAttachment,
      .new_layout = ImageLayout::TransferSource,
  };
  REQUIRE(enc.Barrier(to_transfer_src).has_value());

  REQUIRE(enc.CopyTextureToBuffer(rt_tex, ImageLayout::TransferSource, rt_readback,
                                  {.buffer_offset = 0u,
                                   .texture = {.aspect = ImageAspect::Color,
                                               .width = kTexDim,
                                               .height = kTexDim,
                                               .depth = 1u}})
              .has_value());

  auto pt_res = rhi.Submit(std::move(enc));
  REQUIRE(pt_res.has_value());

  auto wait_res = rhi.Wait(*pt_res);
  REQUIRE(wait_res.has_value());
  CHECK(*wait_res);

  {
    REQUIRE(rhi.InvalidateMappedBuffer(dst_buf, 0, kCopyBytes).has_value());
    auto mapped = rhi.MapBuffer(dst_buf);
    REQUIRE(mapped.has_value());
    REQUIRE(mapped->size() >= kCopyBytes);
    CHECK((*mapped)[0] == std::byte{0x5A});
    CHECK((*mapped)[kCopyBytes - 1u] == std::byte{0x5A});
  }

#if (defined(MOSAIC_RHI_IS_VULKAN) && MOSAIC_RHI_IS_VULKAN) ||                                     \
    (defined(MOSAIC_RHI_BACKEND_VULKAN) && MOSAIC_RHI_BACKEND_VULKAN)
  {
    REQUIRE(rhi.InvalidateMappedBuffer(rt_readback, 0, kTexBytes).has_value());
    auto mapped = rhi.MapBuffer(rt_readback);
    REQUIRE(mapped.has_value());
    REQUIRE(mapped->size() >= kTexBytes);
    const auto r = static_cast<int>(std::to_integer<u8>((*mapped)[0]));
    const auto g = static_cast<int>(std::to_integer<u8>((*mapped)[1]));
    const auto b = static_cast<int>(std::to_integer<u8>((*mapped)[2]));
    const auto a = static_cast<int>(std::to_integer<u8>((*mapped)[3]));
    CHECK(std::abs(r - 64) <= 2);
    CHECK(std::abs(g - 128) <= 2);
    CHECK(std::abs(b - 191) <= 2);
    CHECK(a == 255);
  }
#endif

  /* 2b. Buffer fill and per-mip views of one texture. */
  {
    auto filled = rhi.CreateBuffer(
        {.size = 64u, .usage = BufferUsage::TransferDestination, .memory = MemoryAccess::Readback});
    REQUIRE(filled.has_value());
    auto chain = rhi.CreateTexture({.format = Format::R8G8B8A8_UNORM,
                                    .width = kTexDim,
                                    .height = kTexDim,
                                    .mip_levels = 2u,
                                    .usage = TextureUsage::Sampled | TextureUsage::Storage});
    REQUIRE(chain.has_value());
    auto mip0 = rhi.CreateTextureView({.texture = *chain, .first_mip = 0u});
    auto mip1 = rhi.CreateTextureView(
        {.texture = *chain, .first_mip = 1u, .sampled = false, .storage = true});
    REQUIRE(mip0.has_value());
    REQUIRE(mip1.has_value());
    CHECK(rhi.GetBindlessIndex(*mip0, DescriptorTable::SampledImage).has_value());
    CHECK(rhi.GetBindlessIndex(*mip1, DescriptorTable::StorageImage).has_value());

    auto fill_enc_res = rhi.BeginCommands(QueueType::Graphics);
    REQUIRE(fill_enc_res.has_value());
    auto fill_enc = std::move(*fill_enc_res);
    REQUIRE(fill_enc.FillBuffer(*filled, 0u, WholeSize, 0xA5A5A5A5u).has_value());
    /* Transfer write -> host read before the readback below. */
    REQUIRE(fill_enc
                .Barrier(MemoryBarrier{
                    .before = {PipelineStage::Transfer, AccessFlags::TransferWrite},
                    .after = {PipelineStage::Host, AccessFlags::HostRead},
                })
                .has_value());
    REQUIRE(fill_enc
                .Barrier(TextureBarrier{
                    .texture = *chain,
                    .before = {PipelineStage::None, AccessFlags::None},
                    .after = {PipelineStage::Compute, AccessFlags::ShaderWrite},
                    .old_layout = ImageLayout::Undefined,
                    .new_layout = ImageLayout::General,
                    .range = {.first_mip = 1u, .mip_count = 1u},
                })
                .has_value());
    REQUIRE(fill_enc.UseResource(*mip1).has_value());
    auto fill_pt = rhi.Submit(std::move(fill_enc));
    REQUIRE(fill_pt.has_value());
    REQUIRE(rhi.Wait(*fill_pt).has_value());
    REQUIRE(rhi.InvalidateMappedBuffer(*filled).has_value());
    auto mapped = rhi.MapBuffer(*filled);
    REQUIRE(mapped.has_value());
    CHECK((*mapped)[0] == std::byte{0xA5});
    CHECK((*mapped)[63] == std::byte{0xA5});

    REQUIRE(rhi.Destroy(*mip0).has_value());
    REQUIRE(rhi.Destroy(*chain).has_value());
    CHECK_FALSE(rhi.GetBindlessIndex(*mip1, DescriptorTable::StorageImage).has_value());
    REQUIRE(rhi.Destroy(*filled).has_value());
  }

  /* 3. Headless compute pipeline creation and dispatch execution. */
  auto cs_res =
      rhi.CreateShader({.stage = ShaderStage::Compute,
                        .bytecode = std::as_bytes(std::span<const u32>{kMinimalComputeSpirv})});
  REQUIRE(cs_res.has_value());
  auto cp_res = rhi.CreateComputePipeline({.shader = *cs_res, .entry = "main"});
  REQUIRE(cp_res.has_value());

  auto comp_enc_res = rhi.BeginCommands(QueueType::Compute);
  REQUIRE(comp_enc_res.has_value());
  auto comp_enc = std::move(*comp_enc_res);
  REQUIRE(comp_enc.BindPipeline(*cp_res).has_value());
  REQUIRE(comp_enc.Dispatch(1u, 1u, 1u).has_value());
  auto comp_pt = rhi.Submit(std::move(comp_enc));
  REQUIRE(comp_pt.has_value());
  auto comp_wait = rhi.Wait(*comp_pt);
  REQUIRE(comp_wait.has_value());
  CHECK(*comp_wait);

  REQUIRE(rhi.Destroy(*cp_res).has_value());
  REQUIRE(rhi.Destroy(*cs_res).has_value());
  REQUIRE(rhi.Destroy(rt_readback).has_value());
  REQUIRE(rhi.Destroy(rt_tex).has_value());
  REQUIRE(rhi.Destroy(src_buf).has_value());
  REQUIRE(rhi.Destroy(dst_buf).has_value());
  REQUIRE(rhi.CollectGarbage().has_value());
}

TEST_CASE("RHI copy and barrier validation contracts") {
  auto device = CreateHeadlessDeviceOrWarn("copy and barrier validation");
  if (!device)
    return;
  auto &rhi = *device;

  auto src = rhi.CreateBuffer({.size = 64u, .usage = BufferUsage::TransferSource});
  auto dst = rhi.CreateBuffer({.size = 64u, .usage = BufferUsage::TransferDestination});
  auto no_copy = rhi.CreateBuffer({.size = 64u, .usage = BufferUsage::Vertex});
  auto tex =
      rhi.CreateTexture({.format = Format::R8G8B8A8_UNORM,
                         .width = 8u,
                         .height = 8u,
                         .mip_levels = 2u,
                         .usage = TextureUsage::Sampled | TextureUsage::TransferDestination});
  REQUIRE(src.has_value());
  REQUIRE(dst.has_value());
  REQUIRE(no_copy.has_value());
  REQUIRE(tex.has_value());

  auto enc_res = rhi.BeginCommands(QueueType::Graphics);
  REQUIRE(enc_res.has_value());
  auto enc = std::move(*enc_res);

  /* Out-of-bounds buffer copy must fail validation. */
  auto bad_range =
      enc.CopyBuffer(*src, *dst, {.source_offset = 32u, .destination_offset = 0u, .size = 64u});
  CHECK_FALSE(bad_range.has_value());
  CHECK(bad_range.error().category == ErrorCategory::InvalidArgument);

  /* Copy using a buffer without TransferSource usage must fail validation. */
  auto bad_usage =
      enc.CopyBuffer(*no_copy, *dst, {.source_offset = 0u, .destination_offset = 0u, .size = 16u});
  CHECK_FALSE(bad_usage.has_value());
  CHECK(bad_usage.error().category == ErrorCategory::InvalidArgument);

  /* Buffer barrier with out-of-range offset or zero size must fail validation. */
  auto bad_buf_barrier_offset = enc.Barrier(BufferBarrier{
      .buffer = *src,
      .before = {PipelineStage::Transfer, AccessFlags::TransferWrite},
      .after = {PipelineStage::Transfer, AccessFlags::TransferRead},
      .offset = 64u,
      .size = 16u,
  });
  CHECK_FALSE(bad_buf_barrier_offset.has_value());

  auto bad_buf_barrier_zero = enc.Barrier(BufferBarrier{
      .buffer = *src,
      .before = {PipelineStage::Transfer, AccessFlags::TransferWrite},
      .after = {PipelineStage::Transfer, AccessFlags::TransferRead},
      .offset = 0u,
      .size = 0u,
  });
  CHECK_FALSE(bad_buf_barrier_zero.has_value());

  /* Non-WSI texture transitioning to ImageLayout::Present must fail validation. */
  auto bad_present_layout = enc.Barrier(TextureBarrier{
      .texture = *tex,
      .before = {PipelineStage::Transfer, AccessFlags::TransferWrite},
      .after = {PipelineStage::None, AccessFlags::None},
      .old_layout = ImageLayout::TransferDestination,
      .new_layout = ImageLayout::Present,
  });
  CHECK_FALSE(bad_present_layout.has_value());

  /* Texture barrier with out-of-range mip must fail validation. */
  auto bad_mip = enc.Barrier(TextureBarrier{
      .texture = *tex,
      .before = {PipelineStage::None, AccessFlags::None},
      .after = {PipelineStage::Transfer, AccessFlags::TransferWrite},
      .old_layout = ImageLayout::Undefined,
      .new_layout = ImageLayout::TransferDestination,
      .range = {.aspects = ImageAspect::Color, .first_mip = 2u, .mip_count = 1u},
  });
  CHECK_FALSE(bad_mip.has_value());

  /* Valid memory, buffer, and texture barriers must succeed. */
  CHECK(enc.Barrier(MemoryBarrier{
                        .before = {PipelineStage::Transfer, AccessFlags::TransferWrite},
                        .after = {PipelineStage::Transfer, AccessFlags::TransferRead},
                    })
            .has_value());
  CHECK(enc.Barrier(BufferBarrier{
                        .buffer = *src,
                        .before = {PipelineStage::Transfer, AccessFlags::TransferWrite},
                        .after = {PipelineStage::Transfer, AccessFlags::TransferRead},
                        .offset = 0u,
                        .size = 64u,
                    })
            .has_value());
  CHECK(enc.Barrier(TextureBarrier{
                        .texture = *tex,
                        .before = {PipelineStage::None, AccessFlags::None},
                        .after = {PipelineStage::Transfer, AccessFlags::TransferWrite},
                        .old_layout = ImageLayout::Undefined,
                        .new_layout = ImageLayout::TransferDestination,
                        .range = {.aspects = ImageAspect::Color, .first_mip = 0u, .mip_count = 2u},
                    })
            .has_value());

  auto pt = rhi.Submit(std::move(enc));
  REQUIRE(pt.has_value());
  REQUIRE(rhi.Wait(*pt).has_value());

  REQUIRE(rhi.Destroy(*tex).has_value());
  REQUIRE(rhi.Destroy(*no_copy).has_value());
  REQUIRE(rhi.Destroy(*dst).has_value());
  REQUIRE(rhi.Destroy(*src).has_value());
  REQUIRE(rhi.CollectGarbage().has_value());
}

TEST_CASE("RHI multi-encoder concurrent command recording") {
  auto device = CreateHeadlessDeviceOrWarn("multi-encoder concurrent recording");
  if (!device)
    return;
  auto &rhi = *device;

  constexpr size_t kWorkers = 4u;
  constexpr u64 kBytes = 128u;
  std::array<BufferHandle, kWorkers> srcs{};
  std::array<BufferHandle, kWorkers> dsts{};

  for (size_t i = 0; i < kWorkers; ++i) {
    auto s = rhi.CreateBuffer(
        {.size = kBytes, .usage = BufferUsage::TransferSource, .memory = MemoryAccess::Upload});
    auto d = rhi.CreateBuffer({.size = kBytes,
                               .usage = BufferUsage::TransferDestination,
                               .memory = MemoryAccess::Readback});
    REQUIRE(s.has_value());
    REQUIRE(d.has_value());
    srcs[i] = *s;
    dsts[i] = *d;

    auto mapped = rhi.MapBuffer(srcs[i]);
    REQUIRE(mapped.has_value());
    std::memset(mapped->data(), static_cast<int>(0x10u + i), static_cast<size_t>(kBytes));
    REQUIRE(rhi.FlushMappedBuffer(srcs[i], 0u, kBytes).has_value());
  }

  std::array<std::optional<CommandEncoder>, kWorkers> encoders{};
  std::array<bool, kWorkers> record_ok{};
  std::vector<std::thread> threads;
  threads.reserve(kWorkers);

  for (size_t i = 0; i < kWorkers; ++i) {
    threads.emplace_back([&, i]() {
      auto enc_res = rhi.BeginCommands(QueueType::Graphics);
      if (!enc_res)
        return;
      auto enc = std::move(*enc_res);
      if (!enc.CopyBuffer(srcs[i], dsts[i],
                          {.source_offset = 0u, .destination_offset = 0u, .size = kBytes}))
        return;
      if (!enc.Barrier(BufferBarrier{
              .buffer = dsts[i],
              .before = {PipelineStage::Transfer, AccessFlags::TransferWrite},
              .after = {PipelineStage::Host, AccessFlags::HostRead},
              .offset = 0u,
              .size = kBytes,
          }))
        return;
      encoders[i].emplace(std::move(enc));
      record_ok[i] = true;
    });
  }
  for (auto &t : threads)
    t.join();

  TimelinePoint last_pt{};
  for (size_t i = 0; i < kWorkers; ++i) {
    REQUIRE(record_ok[i]);
    REQUIRE(encoders[i].has_value());
    auto pt = rhi.Submit(std::move(*encoders[i]));
    REQUIRE(pt.has_value());
    last_pt = *pt;
  }

  auto waited = rhi.Wait(last_pt);
  REQUIRE(waited.has_value());
  CHECK(*waited);

  for (size_t i = 0; i < kWorkers; ++i) {
    REQUIRE(rhi.InvalidateMappedBuffer(dsts[i], 0u, kBytes).has_value());
    auto mapped = rhi.MapBuffer(dsts[i]);
    REQUIRE(mapped.has_value());
    const std::byte expected{static_cast<unsigned char>(0x10u + i)};
    CHECK((*mapped)[0] == expected);
    CHECK((*mapped)[kBytes - 1u] == expected);
  }

  for (size_t i = 0; i < kWorkers; ++i) {
    REQUIRE(rhi.Destroy(srcs[i]).has_value());
    REQUIRE(rhi.Destroy(dsts[i]).has_value());
  }
  REQUIRE(rhi.CollectGarbage().has_value());
}

TEST_CASE("RHI submission and garbage collection race on two threads without losing the device") {
  auto device = CreateHeadlessDeviceOrWarn("concurrent submit and collect");
  if (!device)
    return;

  std::atomic<bool> done{false};
  std::atomic<bool> collect_ok{true};
  std::thread collector([&] {
    while (!done.load(std::memory_order_acquire))
      if (!device->CollectGarbage())
        collect_ok.store(false, std::memory_order_relaxed);
  });
  u32 submitted = 0u;
  constexpr u32 kSubmits = 20000u;
  while (submitted < kSubmits && device->Signal(QueueType::Graphics))
    ++submitted;
  done.store(true, std::memory_order_release);
  collector.join();
  CHECK(submitted == kSubmits);
  CHECK(collect_ok.load());
}

TEST_CASE("RHI QueryMemoryBudget tracks buffer and texture lifecycle") {
  auto device = CreateHeadlessDeviceOrWarn("QueryMemoryBudget lifecycle");
  if (!device)
    return;
  auto &rhi = *device;

  const MemoryBudget before = rhi.QueryMemoryBudget();
  CHECK(before.device_budget_bytes > 0u);
  CHECK(before.device_budget_mb > 0.0f);

  constexpr u64 kBufBytes = 1024u * 1024u;
  auto buf = rhi.CreateBuffer({.size = kBufBytes, .usage = BufferUsage::Storage});
  auto tex = rhi.CreateTexture({.format = Format::R8G8B8A8_UNORM,
                                .width = 256u,
                                .height = 256u,
                                .usage = TextureUsage::Sampled});
  REQUIRE(buf.has_value());
  REQUIRE(tex.has_value());

  const MemoryBudget during = rhi.QueryMemoryBudget();
  CHECK(during.device_used_bytes > before.device_used_bytes);
  CHECK(during.device_used_mb > before.device_used_mb);

  REQUIRE(rhi.Destroy(*tex).has_value());
  REQUIRE(rhi.Destroy(*buf).has_value());
  REQUIRE(rhi.CollectGarbage().has_value());

  const MemoryBudget after = rhi.QueryMemoryBudget();
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
  CHECK(after.device_used_bytes == 0u);
  CHECK(after.device_used_mb == 0.0f);
#else
  CHECK(after.device_used_bytes <= during.device_used_bytes);
#endif
}

TEST_CASE("RHI validation-disabled OOB copy safety and FlushPipelineCache") {
  auto dev_res = RhiDevice::Create({.presentation_window = {}, .validation = false});
  if (!dev_res) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
    REQUIRE_MESSAGE(dev_res.has_value(), "Null RHI RhiDevice::Create(validation=false) failed: ",
                    dev_res.error().message);
#else
    MESSAGE("Skipping validation-disabled RHI test without Vulkan ICD: ", dev_res.error().message);
    return;
#endif
  }
  auto &rhi = **dev_res;

  auto src = rhi.CreateBuffer({.size = 32u, .usage = BufferUsage::TransferSource});
  auto dst = rhi.CreateBuffer({.size = 32u, .usage = BufferUsage::TransferDestination});
  auto tex =
      rhi.CreateTexture({.format = Format::R8G8B8A8_UNORM,
                         .width = 4u,
                         .height = 4u,
                         .mip_levels = 1u,
                         .usage = TextureUsage::Sampled | TextureUsage::TransferDestination});
  REQUIRE(src.has_value());
  REQUIRE(dst.has_value());
  REQUIRE(tex.has_value());

  auto enc_res = rhi.BeginCommands(QueueType::Graphics);
  REQUIRE(enc_res.has_value());
  auto enc = std::move(*enc_res);

  /* Out-of-bounds buffer and buffer-to-texture copies must be rejected or
   * safely ignored without UB/crash even when DeviceDesc::validation == false. */
  (void)enc.CopyBuffer(*src, *dst, {.source_offset = 16u, .destination_offset = 0u, .size = 32u});
  (void)enc.CopyBufferToTexture(
      *src, *tex, ImageLayout::TransferDestination,
      BufferTextureCopy{
          .buffer_offset = 16u,
          .texture = {.mip = 0u, .layer = 0u, .width = 4u, .height = 4u, .depth = 1u}});
  auto sub = rhi.Submit(std::move(enc));
  if (sub.has_value()) {
    CHECK(rhi.Wait(*sub).has_value());
  }

  /* FlushPipelineCache must succeed cleanly. */
  CHECK(rhi.FlushPipelineCache().has_value());

  REQUIRE(rhi.Destroy(*tex).has_value());
  REQUIRE(rhi.Destroy(*dst).has_value());
  REQUIRE(rhi.Destroy(*src).has_value());
  REQUIRE(rhi.CollectGarbage().has_value());
}

} /* namespace */

TEST_CASE("A device names the resources that outlive it") {
  struct LeakSink final : logging::Sink {
    std::mutex mutex;
    std::string text;
    LeakSink() { logging::AddSink(this); }
    ~LeakSink() override { logging::RemoveSink(this); }
    void Write(logging::Priority, std::string_view line) override {
      const std::scoped_lock lock(mutex);
      if (line.contains("still alive"))
        text += line;
    }
  } sink;
  const BufferDesc buffer{
      .size = 64u, .usage = BufferUsage::Uniform, .memory = MemoryAccess::Upload};

  auto device = CreateHeadlessDeviceOrWarn("leak report test");
  if (!device)
    return;
  const auto destroyed = device->CreateBuffer(buffer);
  REQUIRE(destroyed.has_value());
  REQUIRE(device->Destroy(*destroyed).has_value());
  device.reset();
  logging::Flush();
  CHECK(sink.text.empty());

  device = CreateHeadlessDeviceOrWarn("leak report test");
  REQUIRE(device);
  REQUIRE(device->CreateBuffer(buffer).has_value());
  REQUIRE(device->CreateBuffer(buffer).has_value());
  device.reset();
  logging::Flush();
  CHECK(sink.text.contains("2 x buffer"));
}

TEST_CASE("DeviceCaps exposes anisotropy/depth clamp, GetBufferLastUse, and tessellation stages") {
  auto device = CreateHeadlessDeviceOrWarn("phase 1c rhi test");
  if (!device)
    return;
  const DeviceCaps caps = device->GetCaps();
  CHECK(caps.max_sampler_anisotropy >= 1.0f);
  CHECK_FALSE(device->GetBufferLastUse(BufferHandle{}).has_value());

  const auto buf = device->CreateBuffer(
      {.size = 64u, .usage = BufferUsage::Storage | BufferUsage::TransferDestination});
  REQUIRE(buf.has_value());
  const auto last_idle = device->GetBufferLastUse(*buf);
  REQUIRE(last_idle.has_value());
  CHECK((*last_idle)[0] == 0u);

  auto enc = device->BeginCommands(QueueType::Graphics);
  REQUIRE(enc.has_value());
  REQUIRE(enc->UseResource(*buf).has_value());
  const auto last_pinned = device->GetBufferLastUse(*buf);
  REQUIRE(last_pinned.has_value());
  CHECK((*last_pinned)[0] > 0u);
  if (caps.tessellation_shader) {
    CHECK(enc->Barrier(BufferBarrier{
                           .buffer = *buf,
                           .before = {PipelineStage::Transfer, AccessFlags::TransferWrite},
                           .after = {PipelineStage::TessellationControl |
                                         PipelineStage::TessellationEvaluation,
                                     AccessFlags::ShaderRead},
                           .size = WholeSize,
                       })
              .has_value());
  }
  const auto pt = device->Submit(std::move(*enc));
  REQUIRE(pt.has_value());
  REQUIRE(device->Wait(*pt).has_value());
  REQUIRE(device->Destroy(*buf).has_value());
  REQUIRE(device->CollectGarbage().has_value());
}
