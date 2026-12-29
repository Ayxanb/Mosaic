#include <doctest.h>

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

#include <mosaic/gfx/frame_graph_sink.hpp>
#include <mosaic/gfx_3d/gpu_scene.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx_3d/render_passes.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace {

using namespace mosaic;
using namespace mosaic::gfx;
using namespace mosaic::gfx_3d;

} /* namespace */

TEST_SUITE("RenderContext") {

  TEST_CASE("RenderContext move semantics and uninitialized safety") {
    static_assert(!std::is_copy_constructible_v<RenderContext>);
    static_assert(!std::is_copy_assignable_v<RenderContext>);
    static_assert(std::is_nothrow_move_constructible_v<RenderContext>);
    static_assert(std::is_nothrow_move_assignable_v<RenderContext>);
    static_assert(!std::is_copy_constructible_v<FrameBuilder>);
    static_assert(!std::is_copy_assignable_v<FrameBuilder>);
    static_assert(std::is_nothrow_move_constructible_v<FrameBuilder>);
    static_assert(std::is_nothrow_move_assignable_v<FrameBuilder>);

    RenderContext a;
    CHECK_FALSE(a.IsReady());
    CHECK_FALSE(a.HasSwapchain());
    CHECK(a.Width() == 0u);
    CHECK(a.Height() == 0u);

    RenderContext b(std::move(a));
    CHECK_FALSE(b.IsReady());

    auto dev_res = rhi::RhiDevice::Create({});
    if (dev_res) {
      auto &dev = *dev_res->get();
      auto bf = b.BeginFrame(dev);
      CHECK_FALSE(bf.has_value());
      CHECK_FALSE(b.SetVsync(dev, false).has_value());
      b.Destroy(dev);
    }
  }

  TEST_CASE("TargetPool creates, reuses, recreates on size or format change, and destroys") {
    auto dev_res = rhi::RhiDevice::Create({});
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

    TargetPool pool;
    CHECK(pool.Count() == 0u);
    CHECK(pool.EstimatedBytes() == 0ull);
    CHECK(pool.Find("HdrColor") == nullptr);

    auto t0 = pool.GetOrCreateTarget(dev, "HdrColor", rhi::Format::R16G16B16A16_FLOAT, 320u, 180u);
    REQUIRE(t0.has_value());
    CHECK(static_cast<bool>(t0->texture));
    CHECK(t0->width == 320u);
    CHECK(t0->height == 180u);
    CHECK(t0->format == rhi::Format::R16G16B16A16_FLOAT);
    CHECK(pool.Count() == 1u);
    /* Real devices pad allocations. */
    CHECK(pool.EstimatedBytes() >= 320ull * 180ull * 8ull);
    CHECK(pool.EstimatedBytes() < 2ull * 320ull * 180ull * 8ull);
    CHECK(pool.Find("HdrColor") != nullptr);

    /* Same parameters reuse the existing pooled target without reallocation. */
    auto t1 = pool.GetOrCreateTarget(dev, "HdrColor", rhi::Format::R16G16B16A16_FLOAT, 320u, 180u);
    REQUIRE(t1.has_value());
    CHECK(t1->texture == t0->texture);
    CHECK(t1->bindless_slot == t0->bindless_slot);
    CHECK(pool.Count() == 1u);

    /* Dimension change recreates the target under the same name. */
    auto t2 = pool.GetOrCreateTarget(dev, "HdrColor", rhi::Format::R16G16B16A16_FLOAT, 640u, 360u);
    REQUIRE(t2.has_value());
    CHECK(static_cast<bool>(t2->texture));
    CHECK(t2->width == 640u);
    CHECK(t2->height == 360u);
    CHECK(pool.Count() == 1u);
    CHECK(pool.EstimatedBytes() >= 640ull * 360ull * 8ull);
    CHECK(pool.EstimatedBytes() < 2ull * 640ull * 360ull * 8ull);

    /* Format change recreates the target under the same name. */
    auto t3 = pool.GetOrCreateTarget(dev, "HdrColor", rhi::Format::R8G8B8A8_UNORM, 640u, 360u);
    REQUIRE(t3.has_value());
    CHECK(static_cast<bool>(t3->texture));
    CHECK(t3->format == rhi::Format::R8G8B8A8_UNORM);
    CHECK(pool.Count() == 1u);
    CHECK(pool.EstimatedBytes() >= 640ull * 360ull * 4ull);
    CHECK(pool.EstimatedBytes() < 2ull * 640ull * 360ull * 4ull);

    /* Depth target auto-deduces DepthStencilAttachment usage. */
    auto depth = pool.GetOrCreateTarget(dev, "SceneDepth", rhi::Format::D32_FLOAT, 640u, 360u);
    REQUIRE(depth.has_value());
    CHECK(static_cast<bool>(depth->texture));
    CHECK(pool.Count() == 2u);

    pool.DestroyAll(dev);
    CHECK(pool.Count() == 0u);
    CHECK(pool.EstimatedBytes() == 0ull);
    CHECK(pool.Find("HdrColor") == nullptr);
  }

  TEST_CASE("Transient targets share memory only when their lifetimes are disjoint") {
    auto dev_res = rhi::RhiDevice::Create({});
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
    RenderContext ctx;
    REQUIRE(ctx.Initialize(dev, {.width = 64u, .height = 64u, .create_swapchain = false}));

    struct Frame {
      GraphHandle a, b, c, history;
      u32 slot_in_pass = 0u, early_slot = 0u;
    };
    /* C lives through the frame, A before B, and History is read before it is written. */
    const auto run = [&](u32 width, bool with_b = true, bool early = false) {
      auto frame = ctx.BeginFrame(dev);
      REQUIRE(frame.has_value());
      Frame out;
      if (frame->IsSkipped()) {
        return out;
      }
      constexpr auto kFormat = rhi::Format::R8G8B8A8_UNORM;
      out.a = frame->Target("A", kFormat, width, 64u);
      out.c = frame->Target("C", kFormat, width, 64u);
      out.history = frame->HistoryTarget("History", kFormat, width, 64u);
      if (early) {
        out.early_slot = frame->BindlessSlot(out.a);
      }
      const auto nothing = [](RenderPassCtx &) -> VoidResult { return {}; };
      frame->AddPass("Previous").Read(out.history).SideEffect().Execute(nothing);
      frame->AddPass("WriteA").Write(out.a).Write(out.c).Write(out.history).Execute(nothing);
      frame->AddPass("ReadA").Read(out.a).SideEffect().Execute(
          [&](RenderPassCtx &pass) -> VoidResult {
            out.slot_in_pass = pass.BindlessSlot(out.a);
            return {};
          });
      if (with_b) {
        out.b = frame->Target("B", kFormat, width, 64u);
        frame->AddPass("WriteB").Write(out.b).After("ReadA").Execute(nothing);
        frame->AddPass("ReadB").Read(out.b).SideEffect().Execute(nothing);
      }
      frame->AddPass("ReadC").Read(out.c).Read(out.history).SideEffect().Execute(nothing);
      REQUIRE(ctx.EndFrame(dev, *frame).has_value());
      return out;
    };
    const auto texture = [&](const char *name) { return ctx.Targets().Find(name)->texture; };
    const auto placed = [&](const char *name) { return ctx.Targets().PlacementOf(name); };

    const Frame first = run(64u);
    REQUIRE(placed("A").has_value());
    REQUIRE(placed("B").has_value());
    REQUIRE(placed("C").has_value());
    CHECK_FALSE(placed("History").has_value());
    CHECK(placed("A")->heap == placed("B")->heap);
    CHECK(placed("A")->offset == placed("B")->offset);
    CHECK(placed("A")->offset != placed("C")->offset);
    CHECK(first.slot_in_pass == ctx.Targets().Find("A")->bindless_slot);
    CHECK(ctx.Targets().UnaliasedBytes() == 4u * 64u * 64u * 4u);
    CHECK(ctx.Targets().EstimatedBytes() == 3u * 64u * 64u * 4u);

    /* An unchanged graph allocates nothing, and history keeps its layout. */
    const rhi::TextureHandle a = texture("A");
    const rhi::TextureHandle history = texture("History");
    const u64 used = dev.QueryMemoryBudget().device_used_bytes;
    const Frame second = run(64u);
    CHECK(texture("A") == a);
    CHECK(texture("History") == history);
    CHECK(dev.QueryMemoryBudget().device_used_bytes == used);
    const auto &barriers = ctx.LastFrameGraph().Compiled().texture_barriers;
    const auto previous =
        std::ranges::find(barriers, second.history.id, &rhi::TextureBarrierDesc::resource_id);
    REQUIRE(previous != barriers.end());
    CHECK(previous->old_layout != rhi::ImageLayout::Undefined);

    /* Resizing with frames in flight replaces the heap; minimizing keeps it. */
    const rhi::MemoryHeapHandle heap = placed("A")->heap;
    (void)run(128u);
    CHECK_FALSE(placed("A")->heap == heap);
    CHECK(ctx.Targets().EstimatedBytes() == 3u * 128u * 64u * 4u);
    const rhi::TextureHandle resized = texture("A");
    REQUIRE(ctx.Resize(dev, 0u, 0u));
    (void)run(128u);
    REQUIRE(ctx.Resize(dev, 64u, 64u));
    (void)run(128u);
    CHECK(texture("A") == resized);

    /* A target that leaves the graph gives its memory up. */
    (void)run(128u, false);
    CHECK(ctx.Targets().Find("B") == nullptr);

    /* A slot read before compile stays right, so the target is not aliased. */
    const Frame early = run(128u, true, true);
    CHECK_FALSE(placed("A").has_value());
    CHECK(early.early_slot != 0u);
    CHECK(early.early_slot == early.slot_in_pass);

    ctx.SetTargetAliasing(false);
    (void)run(128u);
    CHECK_FALSE(placed("B").has_value());
    CHECK(texture("A") != texture("B"));
    CHECK(ctx.Targets().EstimatedBytes() == ctx.Targets().UnaliasedBytes());
    ctx.Destroy(dev);
  }

  TEST_CASE("FrameGraphSink emits color, depth/stencil, present, and buffer barriers") {
    auto dev_res = rhi::RhiDevice::Create({});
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

    auto tex_color = dev.CreateTexture({
        .format = rhi::Format::R8G8B8A8_UNORM,
        .width = 64u,
        .height = 64u,
        .usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
        .debug_name = "SinkColor",
    });
    auto tex_depth = dev.CreateTexture({
        .format = rhi::Format::D32_FLOAT_S8_UINT,
        .width = 64u,
        .height = 64u,
        .usage = rhi::TextureUsage::DepthStencilAttachment | rhi::TextureUsage::Sampled,
        .debug_name = "SinkDepth",
    });
    auto buf_indirect = dev.CreateBuffer({
        .size = 256ull,
        .usage = rhi::BufferUsage::Storage | rhi::BufferUsage::Indirect,
        .memory = rhi::MemoryAccess::Device,
        .debug_name = "SinkIndirect",
    });
    REQUIRE(tex_color.has_value());
    REQUIRE(tex_depth.has_value());
    REQUIRE(buf_indirect.has_value());

    /* Only a swapchain image may transition to Present, and only the Null device has a swapchain
     * without a window; elsewhere a plain texture takes its place. */
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
    constexpr rhi::ImageLayout kFinalLayout = rhi::ImageLayout::Present;
    auto swapchain = dev.CreateSwapchain({.width = 64u, .height = 64u});
    REQUIRE(swapchain.has_value());
    auto acquired = dev.Acquire(*swapchain);
    REQUIRE(acquired.has_value());
    const rhi::TextureHandle final_image = acquired->image;
#else
    constexpr rhi::ImageLayout kFinalLayout = rhi::ImageLayout::ShaderReadOnly;
    auto tex_final = dev.CreateTexture({
        .format = rhi::Format::R8G8B8A8_UNORM,
        .width = 64u,
        .height = 64u,
        .usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
        .debug_name = "SinkFinal",
    });
    REQUIRE(tex_final.has_value());
    const rhi::TextureHandle final_image = *tex_final;
#endif

    auto enc_res = dev.BeginCommands(rhi::QueueType::Graphics);
    REQUIRE(enc_res.has_value());

    FrameGraphSink sink(*enc_res);
    sink.BindTexture(4u, final_image);
    sink.BindTexture(1u, *tex_color, false, false);
    sink.BindTexture(2u, *tex_depth, true, true);
    sink.BindBuffer(3u, *buf_indirect, true);

    sink.EmitTextureBarrier({
        .resource_id = 1u,
        .src_stage = rhi::PipelineStage::None,
        .dst_stage = rhi::PipelineStage::ColorOutput,
        .src_access = rhi::AccessFlags::None,
        .dst_access = rhi::AccessFlags::ColorWrite,
        .old_layout = rhi::ImageLayout::Undefined,
        .new_layout = rhi::ImageLayout::ColorAttachment,
    });
    sink.EmitTextureBarrier({
        .resource_id = 2u,
        .src_stage = rhi::PipelineStage::DepthStencil,
        .dst_stage = rhi::PipelineStage::DepthStencil,
        .src_access = rhi::AccessFlags::DepthStencilWrite,
        .dst_access = rhi::AccessFlags::ShaderRead,
        .old_layout = rhi::ImageLayout::DepthStencilAttachment,
        .new_layout = rhi::ImageLayout::DepthStencilAttachment,
    });
    sink.EmitTextureBarrier({
        .resource_id = 2u,
        .src_stage = rhi::PipelineStage::DepthStencil,
        .dst_stage = rhi::PipelineStage::FragmentShader,
        .src_access = rhi::AccessFlags::DepthStencilWrite,
        .dst_access = rhi::AccessFlags::ShaderRead,
        .old_layout = rhi::ImageLayout::DepthStencilAttachment,
        .new_layout = rhi::ImageLayout::ShaderReadOnly,
    });
    sink.EmitTextureBarrier({
        .resource_id = 4u,
        .src_stage = rhi::PipelineStage::ColorOutput,
        .dst_stage = rhi::PipelineStage::None,
        .src_access = rhi::AccessFlags::ColorWrite,
        .dst_access = rhi::AccessFlags::None,
        .old_layout = rhi::ImageLayout::ColorAttachment,
        .new_layout = kFinalLayout,
    });
    sink.EmitBufferBarrier({
        .resource_id = 3u,
        .src_stage = rhi::PipelineStage::Compute,
        .dst_stage = rhi::PipelineStage::VertexShader,
        .src_access = rhi::AccessFlags::ShaderWrite,
        .dst_access = rhi::AccessFlags::ShaderRead,
    });
    sink.BeginPass("TestSinkPass", rhi::QueueType::Graphics, {});
    sink.EndPass();
    REQUIRE(sink.FinishFrame().has_value());
    CHECK(sink.EmittedDebugLabelCount() == 1u);
    CHECK(sink.LastFlushedMemoryBarriers().empty());

    CHECK(sink.EmittedTextureBarrierCount() == 4u);
    CHECK(sink.EmittedBufferBarrierCount() == 1u);
    REQUIRE(sink.LastFlushedTextureBarriers().size() == 4u);
    CHECK(sink.LastFlushedTextureBarriers()[1].after.access == rhi::AccessFlags::DepthStencilRead);
    CHECK((sink.LastFlushedTextureBarriers()[1].after.access & rhi::AccessFlags::ShaderRead) ==
          rhi::AccessFlags::None);
    CHECK(sink.LastFlushedBufferBarriers().size() == 1u);

    /* An aliased first use adds a global barrier beside the image barrier. */
    sink.EmitTextureBarrier({
        .resource_id = 1u,
        .src_stage = rhi::PipelineStage::Compute,
        .dst_stage = rhi::PipelineStage::ColorOutput,
        .src_access = rhi::AccessFlags::ShaderWrite,
        .dst_access = rhi::AccessFlags::ColorWrite,
        .old_layout = rhi::ImageLayout::Undefined,
        .new_layout = rhi::ImageLayout::ColorAttachment,
        .aliasing = true,
    });
    REQUIRE(sink.FinishFrame().has_value());
    REQUIRE(sink.LastFlushedMemoryBarriers().size() == 1u);
    CHECK(sink.LastFlushedMemoryBarriers()[0].before.stage == rhi::PipelineStage::Compute);
    CHECK(sink.LastFlushedMemoryBarriers()[0].before.access == rhi::AccessFlags::ShaderWrite);

#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
    auto submit_res = dev.Submit(std::move(*enc_res), {.acquisition = &*acquired});
    REQUIRE(submit_res.has_value());
    (void)dev.Wait(*submit_res);
    REQUIRE(dev.ReleaseAcquiredImage(*acquired).has_value());
    (void)dev.Destroy(*swapchain);
#else
    auto submit_res = dev.Submit(std::move(*enc_res));
    REQUIRE(submit_res.has_value());
    (void)dev.Wait(*submit_res);
    (void)dev.Destroy(*tex_final);
#endif

    (void)dev.Destroy(*buf_indirect);
    (void)dev.Destroy(*tex_depth);
    (void)dev.Destroy(*tex_color);
  }

  TEST_CASE(
      "RenderContext minimal 1-pass frame, multi-writer chain, dead-pass culling, and errors") {
    auto dev_res = rhi::RhiDevice::Create({});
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

    RenderContext ctx;
    REQUIRE(ctx.Initialize(dev, {.width = 320u,
                                 .height = 180u,
                                 .vsync = false,
                                 .enable_gpu_profiler = false,
                                 .create_swapchain = false})
                .has_value());
    CHECK(ctx.IsReady());
    CHECK_FALSE(ctx.HasSwapchain());
    CHECK(ctx.Width() == 320u);
    CHECK(ctx.Height() == 180u);

    /* Minimal 1-pass offscreen frame with zero 3D/PBR passes. */
    {
      auto frame_res = ctx.BeginFrame(dev);
      REQUIRE(frame_res.has_value());
      auto &frame = *frame_res;
      CHECK_FALSE(frame.IsSkipped());

      const GraphHandle target = frame.Target("Minimal2D", rhi::Format::R8G8B8A8_UNORM);
      CHECK(target.IsValid());

      bool executed = false;
      frame.AddPass("SinglePass2D")
          .Write(target, rhi::ImageLayout::ColorAttachment)
          .SideEffect(true)
          .Execute([&](RenderPassCtx &pctx) -> VoidResult {
            executed = true;
            CHECK(pctx.width == 320u);
            CHECK(pctx.height == 180u);
            CHECK(static_cast<bool>(pctx.Texture(target)));
            CHECK(pctx.TextureFormat(target) == rhi::Format::R8G8B8A8_UNORM);
            return {};
          });

      REQUIRE(ctx.EndFrame(dev, frame).has_value());
      CHECK(executed);
      CHECK(ctx.FrameIndex() == 1u);
    }

    /* Multi-writer chain ordering + dead-pass culling. */
    {
      auto frame_res = ctx.BeginFrame(dev);
      REQUIRE(frame_res.has_value());
      auto &frame = *frame_res;

      const GraphHandle color = frame.Target("ChainColor", rhi::Format::R16G16B16A16_FLOAT);
      const GraphHandle unused = frame.Target("UnusedTarget", rhi::Format::R8G8B8A8_UNORM);

      auto ext_buf_res = dev.CreateBuffer({
          .size = 64ull,
          .usage = rhi::BufferUsage::Uniform,
          .memory = rhi::MemoryAccess::Upload,
          .debug_name = "ExternalUniforms",
      });
      REQUIRE(ext_buf_res.has_value());
      const GraphHandle ext_buf = frame.ImportBuffer("ExternalUniforms", *ext_buf_res, 64ull);

      std::vector<std::string> order;
      bool dead_ran = false;

      frame.AddPass("PassDead")
          .Write(unused, rhi::ImageLayout::ColorAttachment)
          .Execute([&](RenderPassCtx &) -> VoidResult {
            dead_ran = true;
            return {};
          });

      frame.AddPass("PassWriterA")
          .ReadBuffer(ext_buf)
          .Write(color, rhi::ImageLayout::ColorAttachment)
          .Execute([&](RenderPassCtx &pctx) -> VoidResult {
            CHECK(static_cast<bool>(pctx.Buffer(ext_buf)));
            order.emplace_back("A");
            return {};
          });

      frame.AddPass("PassWriterB")
          .Read(color, rhi::ImageLayout::ShaderReadOnly)
          .Write(color, rhi::ImageLayout::ColorAttachment)
          .After("PassWriterA")
          .Execute([&](RenderPassCtx &) -> VoidResult {
            order.emplace_back("B");
            return {};
          });

      frame.AddPass("PassSinkC")
          .Read(color, rhi::ImageLayout::ShaderReadOnly)
          .After("PassWriterB")
          .SideEffect(true)
          .Execute([&](RenderPassCtx &) -> VoidResult {
            order.emplace_back("C");
            return {};
          });

      REQUIRE(ctx.EndFrame(dev, frame).has_value());
      CHECK_FALSE(dead_ran);
      REQUIRE(order.size() == 3u);
      CHECK(order[0] == "A");
      CHECK(order[1] == "B");
      CHECK(order[2] == "C");

      ctx.WaitIdle(dev);
      (void)dev.Destroy(*ext_buf_res);
    }

    /* Pass error propagation through EndFrame. */
    {
      auto frame_res = ctx.BeginFrame(dev);
      REQUIRE(frame_res.has_value());
      auto &frame = *frame_res;

      const GraphHandle target = frame.Target("Minimal2D", rhi::Format::R8G8B8A8_UNORM);
      frame.AddPass("FailingPass")
          .Write(target, rhi::ImageLayout::ColorAttachment)
          .SideEffect(true)
          .Execute([](RenderPassCtx &) -> VoidResult {
            return std::unexpected(Error{ErrorCategory::DeviceFailure, "Intentional pass failure"});
          });

      auto err_res = ctx.EndFrame(dev, frame);
      CHECK_FALSE(err_res.has_value());
    }

    ctx.Destroy(dev);
    CHECK_FALSE(ctx.IsReady());
  }

  TEST_CASE("GPU timings name the frame they were measured in") {
    auto dev_res = rhi::RhiDevice::Create({});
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
    RenderContext ctx;
    REQUIRE(ctx.Initialize(dev, {.width = 64u, .height = 64u, .create_swapchain = false}));
    CHECK_FALSE(ctx.LastGpuTimingsFrame().has_value());
    std::optional<u64> last;
    for (u64 index = 0u; index < 12u; ++index) {
      auto frame = ctx.BeginFrame(dev);
      REQUIRE(frame.has_value());
      frame->AddPass("Timed").SideEffect(true).Execute([&](RenderPassCtx &pass) -> VoidResult {
        ScopedGpuTimestamp timestamp(pass.encoder, "Timed" + std::to_string(index),
                                     pass.gpu_profiler_enabled);
        return {};
      });
      REQUIRE(ctx.EndFrame(dev, *frame).has_value());
      CHECK(ctx.LastPresentMs() == 0.0); /* nothing to present */
      const auto measured = ctx.LastGpuTimingsFrame();
      if (ctx.LastGpuTimings().empty()) {
        CHECK_FALSE(measured.has_value());
        continue;
      }
      REQUIRE(measured.has_value());
      CHECK(std::string(ctx.LastGpuTimings().front().name) == "Timed" + std::to_string(*measured));
      CHECK(*measured < ctx.FrameIndex());
      CHECK(*measured >= last.value_or(0u));
      last = measured;
    }
    ctx.Destroy(dev);
  }

  TEST_CASE("Views give fixed names and frame sizes their own meaning") {
    auto device = rhi::RhiDevice::Create({});
    if (!device) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
      REQUIRE_MESSAGE(device.has_value(),
                      "Null RHI RhiDevice::Create failed: ", device.error().message);
#else
      MESSAGE("Skipping: no RHI device: ", device.error().message);
      return;
#endif
    }
    RenderContext ctx;
    REQUIRE(ctx.Initialize(**device, {.width = 128u, .height = 72u, .create_swapchain = false}));

    std::vector<std::string> ran;
    /* What a renderer with fixed names does: a target of the frame's size and two ordered passes.
     */
    const auto add = [&ran](FrameBuilder &frame) {
      const GraphHandle color = frame.Target("Color", rhi::Format::R8G8B8A8_UNORM);
      const auto record = [&ran](const char *name) {
        return [&ran, name](RenderPassCtx &pass) -> VoidResult {
          ran.push_back(std::string(name) + " " + std::to_string(pass.width) + "x" +
                        std::to_string(pass.height));
          return {};
        };
      };
      frame.AddPass("Second").Read(color).After("First").After("Shared").SideEffect().Execute(
          record("Second"));
      frame.AddPass("First").Write(color).SideEffect().Execute(record("First"));
      return color;
    };

    auto frame = ctx.BeginFrame(**device);
    REQUIRE(frame.has_value());
    frame->AddPass("Shared").SideEffect().Execute([](RenderPassCtx &) -> VoidResult { return {}; });
    const GraphHandle whole = add(*frame);
    GraphHandle left{};
    GraphHandle nested{};
    {
      const auto view = frame->BeginView("left_", 40u, 30u);
      CHECK(frame->Width() == 40u);
      left = add(*frame);
      {
        const auto inner = frame->BeginView("inset_", 0u, 10u);
        nested = add(*frame);
      }
      CHECK(frame->Height() == 30u);
      CHECK(add(*frame) == left);
    }
    CHECK(frame->Width() == 128u);
    CHECK(frame->Extent(whole) == std::array{128u, 72u});
    CHECK(frame->Extent(left) == std::array{40u, 30u});
    CHECK(frame->Extent(nested) == std::array{40u, 10u});
    /* The second add() in the same view repeated its pass names. */
    CHECK_FALSE(ctx.EndFrame(**device, *frame).has_value());

    ran.clear();
    auto valid = ctx.BeginFrame(**device);
    REQUIRE(valid.has_value());
    valid->AddPass("Shared").SideEffect().Execute([](RenderPassCtx &) -> VoidResult { return {}; });
    (void)add(*valid);
    {
      const auto view = valid->BeginView("left_", 40u, 30u);
      (void)add(*valid);
    }
    const auto ended = ctx.EndFrame(**device, *valid);
    REQUIRE_MESSAGE(ended.has_value(), (ended.has_value() ? "" : ended.error().message));
    REQUIRE(ran.size() == 4u);
    for (const char *size : {" 128x72", " 40x30"}) {
      const auto first = std::ranges::find(ran, std::string("First") + size);
      const auto second = std::ranges::find(ran, std::string("Second") + size);
      REQUIRE(second != ran.end());
      CHECK(first < second);
    }
    ctx.Destroy(**device);
  }

  TEST_CASE("RAII destructors and 0-arg Destroy are idempotent across GPU owners") {
    auto dev_res = rhi::RhiDevice::Create({});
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

    /* Scope-exit RAII teardown without explicit Destroy(dev). */
    {
      TargetPool pool;
      auto target = pool.GetOrCreateTarget(dev, "RaiiColor", rhi::Format::R8G8B8A8_UNORM, 64u, 64u);
      REQUIRE(target.has_value());
      CHECK(pool.Count() == 1u);

      /* Move-assignment releases previous target cleanly. */
      TargetPool pool2;
      auto target2 =
          pool2.GetOrCreateTarget(dev, "RaiiColor2", rhi::Format::R8G8B8A8_UNORM, 32u, 32u);
      REQUIRE(target2.has_value());
      pool2 = std::move(pool);
      CHECK(pool.Count() == 0u);
      CHECK(pool2.Count() == 1u);

      RenderContext ctx;
      REQUIRE(ctx.Initialize(dev, {.width = 64u,
                                   .height = 64u,
                                   .vsync = false,
                                   .enable_gpu_profiler = false,
                                   .create_swapchain = false})
                  .has_value());
      CHECK(ctx.IsReady());

      auto ubo = FrameUniformBuffer::Create(dev);
      REQUIRE(ubo.has_value());
      CHECK(ubo->Current().IsValid());

      GpuScene scene;
      CHECK(scene.Queue().empty());
      CHECK(scene.GetMesh({0u, 1u}) == nullptr);
    }

    /* Explicit 0-arg Destroy() is idempotent when called twice. */
    {
      RenderContext ctx;
      REQUIRE(ctx.Initialize(dev, {.width = 64u,
                                   .height = 64u,
                                   .vsync = false,
                                   .enable_gpu_profiler = false,
                                   .create_swapchain = false})
                  .has_value());
      ctx.Destroy();
      CHECK_FALSE(ctx.IsReady());
      ctx.Destroy();
      CHECK_FALSE(ctx.IsReady());

      auto ubo_res = FrameUniformBuffer::Create(dev);
      REQUIRE(ubo_res.has_value());
      FrameUniformBuffer &ubo = *ubo_res;
      ubo.Destroy();
      CHECK_FALSE(ubo.Current().IsValid());
      ubo.Destroy();
      CHECK_FALSE(ubo.Current().IsValid());
    }
  }

  TEST_CASE("FrameGraphSink honors subresource ranges and strips ShaderWrite on ShaderReadOnly") {
    auto dev_res = rhi::RhiDevice::Create({});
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
    auto tex =
        dev.CreateTexture({.format = rhi::Format::R32_FLOAT,
                           .width = 64u,
                           .height = 64u,
                           .mip_levels = 4u,
                           .array_layers = 2u,
                           .usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::Storage});
    REQUIRE(tex.has_value());

    auto enc = dev.BeginCommands(rhi::QueueType::Graphics);
    REQUIRE(enc.has_value());
    FrameGraphSink sink(*enc);
    sink.BindTexture(0u, *tex, false, false);
    sink.EmitTextureBarrier({
        .resource_id = 0u,
        .src_stage = rhi::PipelineStage::Compute,
        .dst_stage = rhi::PipelineStage::Compute,
        .src_access = rhi::AccessFlags::ShaderWrite,
        .dst_access = rhi::AccessFlags::ShaderWrite,
        .old_layout = rhi::ImageLayout::General,
        .new_layout = rhi::ImageLayout::ShaderReadOnly,
    });
    sink.EmitTextureBarrier({
        .resource_id = 0u,
        .src_stage = rhi::PipelineStage::Compute,
        .dst_stage = rhi::PipelineStage::FragmentShader,
        .src_access = rhi::AccessFlags::ShaderWrite,
        .dst_access = rhi::AccessFlags::ShaderRead,
        .old_layout = rhi::ImageLayout::General,
        .new_layout = rhi::ImageLayout::ShaderReadOnly,
        .base_mip = 1u,
        .mip_count = 2u,
        .base_layer = 1u,
        .layer_count = 1u,
    });
    sink.BeginPass("TestSubres", rhi::QueueType::Graphics, {});
    const auto barriers = sink.LastFlushedTextureBarriers();
    REQUIRE(barriers.size() == 2u);
    CHECK(barriers[0].range.mip_count == rhi::Remaining);
    CHECK(barriers[0].range.layer_count == rhi::Remaining);
    CHECK((static_cast<u64>(barriers[0].after.access) &
           static_cast<u64>(rhi::AccessFlags::ShaderWrite)) == 0ull);
    CHECK(barriers[1].range.first_mip == 1u);
    CHECK(barriers[1].range.mip_count == 2u);
    CHECK(barriers[1].range.first_layer == 1u);
    CHECK(barriers[1].range.layer_count == 1u);
    sink.EndPass();
    REQUIRE(sink.FinishFrame().has_value());
    (void)dev.Submit(std::move(*enc));
    REQUIRE(dev.Destroy(*tex).has_value());
    REQUIRE(dev.CollectGarbage().has_value());
  }

} /* TEST_SUITE("RenderContext") */
