#include <doctest.h>

#include <algorithm>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/gfx/frame_graph.hpp>

namespace {

struct RecordedEvent {
  std::string kind{};
  std::string pass_name{};
  u32 resource_id = 0;
};

class MockRhiCommandSink final : public mosaic::rhi::IRhiCommandSink {
public:
  std::vector<RecordedEvent> events;
  std::vector<mosaic::rhi::TextureBarrierDesc> texture_barriers;
  std::vector<mosaic::rhi::BufferBarrierDesc> buffer_barriers;
  std::vector<std::vector<mosaic::rhi::PassAttachmentDesc>> pass_attachments;
  std::vector<mosaic::rhi::QueueType> pass_queues;

  void EmitTextureBarrier(const mosaic::rhi::TextureBarrierDesc &desc) override {
    texture_barriers.push_back(desc);
    events.push_back(
        RecordedEvent{.kind = "TextureBarrier", .pass_name = {}, .resource_id = desc.resource_id});
  }

  void EmitBufferBarrier(const mosaic::rhi::BufferBarrierDesc &desc) override {
    buffer_barriers.push_back(desc);
    events.push_back(
        RecordedEvent{.kind = "BufferBarrier", .pass_name = {}, .resource_id = desc.resource_id});
  }

  void BeginPass(std::string_view name, mosaic::rhi::QueueType queue,
                 std::span<const mosaic::rhi::PassAttachmentDesc> attachments) override {
    pass_queues.push_back(queue);
    pass_attachments.emplace_back(attachments.begin(), attachments.end());
    events.push_back(
        RecordedEvent{.kind = "BeginPass", .pass_name = std::string(name), .resource_id = 0u});
  }

  void EndPass() override {
    events.push_back(RecordedEvent{.kind = "EndPass", .pass_name = {}, .resource_id = 0u});
  }
};

const mosaic::gfx::ResourceLifetime *FindLifetime(const mosaic::gfx::CompiledFrameGraph &compiled,
                                                  u32 resource_id) {
  for (const auto &lt : compiled.resource_lifetimes) {
    if (lt.resource_id == resource_id) {
      return &lt;
    }
  }
  return nullptr;
}

} /* namespace */

TEST_SUITE("FrameGraph") {

  TEST_CASE("Out-of-order pass registration is reordered into producer -> "
            "consumer order by Kahn topo-sort") {
    mosaic::gfx::FrameGraph fg;

    const u32 scene_color = fg.AddResource(mosaic::gfx::GraphResourceDesc{
        .name = "SceneColor",
        .kind = mosaic::rhi::ResourceKind::Texture,
        .is_external = false,
        .width = 1920u,
        .height = 1080u,
        .format = mosaic::rhi::Format::R16G16B16A16_FLOAT,
        .usage = mosaic::rhi::TextureUsage::ColorAttachment | mosaic::rhi::TextureUsage::Sampled,
    });
    const u32 swapchain = fg.AddResource(mosaic::gfx::GraphResourceDesc{
        .name = "Swapchain",
        .kind = mosaic::rhi::ResourceKind::Texture,
        .is_external = true,
        .width = 1920u,
        .height = 1080u,
        .format = mosaic::rhi::Format::B8G8R8A8_UNORM,
        .usage = mosaic::rhi::TextureUsage::ColorAttachment,
    });

    std::vector<std::string> exec_order;

    /* Register consumer (Tonemap) BEFORE producer (SceneRender). */
    REQUIRE(fg.AddPass(mosaic::gfx::GraphPassDesc{
                           .name = "Tonemap",
                           .queue = mosaic::rhi::QueueType::Graphics,
                           .reads = {{.resource_id = scene_color,
                                      .access = mosaic::rhi::AccessFlags::ShaderRead,
                                      .layout = mosaic::rhi::ImageLayout::ShaderReadOnly}},
                           .writes = {{.resource_id = swapchain,
                                       .access = mosaic::rhi::AccessFlags::ColorWrite,
                                       .layout = mosaic::rhi::ImageLayout::ColorAttachment}},
                           .execute = [&](mosaic::gfx::PassContext &) -> mosaic::gfx::VoidResult {
                             exec_order.push_back("Tonemap");
                             return {};
                           },
                       })
                .has_value());

    REQUIRE(fg.AddPass(mosaic::gfx::GraphPassDesc{
                           .name = "SceneRender",
                           .queue = mosaic::rhi::QueueType::Graphics,
                           .reads = {},
                           .writes = {{.resource_id = scene_color,
                                       .access = mosaic::rhi::AccessFlags::ColorWrite,
                                       .layout = mosaic::rhi::ImageLayout::ColorAttachment}},
                           .execute = [&](mosaic::gfx::PassContext &) -> mosaic::gfx::VoidResult {
                             exec_order.push_back("SceneRender");
                             return {};
                           },
                       })
                .has_value());

    REQUIRE(fg.Compile().has_value());

    const auto &compiled = fg.Compiled();
    REQUIRE(compiled.executed_pass_indices.size() == 2u);
    CHECK(compiled.executed_pass_indices[0] == 1u);
    CHECK(compiled.executed_pass_indices[1] == 0u);
    CHECK(compiled.culled_pass_indices.empty());
    CHECK(fg.Passes()[compiled.executed_pass_indices[0]].name == "SceneRender");
    REQUIRE(fg.Resources().size() == 2u);
    CHECK(fg.Resources()[scene_color].name == "SceneColor");
    CHECK(fg.Resources()[swapchain].is_external);

    mosaic::gfx::PassContext ctx{};
    REQUIRE(fg.Execute(ctx).has_value());
    REQUIRE(exec_order.size() == 2u);
    CHECK(exec_order[0] == "SceneRender");
    CHECK(exec_order[1] == "Tonemap");
  }

  TEST_CASE("Multi-writer chain GBuffer -> Decals -> Lighting -> Swapchain "
            "keeps all 3 alive and culls UnusedPass") {
    mosaic::gfx::FrameGraph fg;

    const u32 gbuffer_albedo = fg.AddResource(mosaic::gfx::GraphResourceDesc{
        .name = "GBufferAlbedo",
        .kind = mosaic::rhi::ResourceKind::Texture,
        .is_external = false,
        .width = 1280u,
        .height = 720u,
        .format = mosaic::rhi::Format::R8G8B8A8_UNORM,
        .usage = mosaic::rhi::TextureUsage::ColorAttachment | mosaic::rhi::TextureUsage::Sampled,
    });
    const u32 swapchain = fg.AddResource(mosaic::gfx::GraphResourceDesc{
        .name = "Swapchain",
        .kind = mosaic::rhi::ResourceKind::Texture,
        .is_external = true,
        .width = 1280u,
        .height = 720u,
        .format = mosaic::rhi::Format::B8G8R8A8_UNORM,
        .usage = mosaic::rhi::TextureUsage::ColorAttachment,
    });
    const u32 unused_debug = fg.AddResource(mosaic::gfx::GraphResourceDesc{
        .name = "UnusedDebugTex",
        .kind = mosaic::rhi::ResourceKind::Texture,
        .is_external = false,
        .width = 512u,
        .height = 512u,
        .format = mosaic::rhi::Format::R8G8B8A8_UNORM,
        .usage = mosaic::rhi::TextureUsage::ColorAttachment,
    });

    std::vector<std::string> exec_order;

    REQUIRE(fg.AddPass(mosaic::gfx::GraphPassDesc{
                           .name = "GBuffer",
                           .writes = {{.resource_id = gbuffer_albedo,
                                       .access = mosaic::rhi::AccessFlags::ColorWrite,
                                       .layout = mosaic::rhi::ImageLayout::ColorAttachment}},
                           .execute = [&](mosaic::gfx::PassContext &) -> mosaic::gfx::VoidResult {
                             exec_order.push_back("GBuffer");
                             return {};
                           },
                       })
                .has_value());

    REQUIRE(fg.AddPass(mosaic::gfx::GraphPassDesc{
                           .name = "Decals",
                           .reads = {{.resource_id = gbuffer_albedo,
                                      .access = mosaic::rhi::AccessFlags::ColorWrite,
                                      .layout = mosaic::rhi::ImageLayout::ColorAttachment}},
                           .writes = {{.resource_id = gbuffer_albedo,
                                       .access = mosaic::rhi::AccessFlags::ColorWrite,
                                       .layout = mosaic::rhi::ImageLayout::ColorAttachment}},
                           .execute = [&](mosaic::gfx::PassContext &) -> mosaic::gfx::VoidResult {
                             exec_order.push_back("Decals");
                             return {};
                           },
                       })
                .has_value());

    REQUIRE(fg.AddPass(mosaic::gfx::GraphPassDesc{
                           .name = "UnusedPass",
                           .writes = {{.resource_id = unused_debug,
                                       .access = mosaic::rhi::AccessFlags::ColorWrite,
                                       .layout = mosaic::rhi::ImageLayout::ColorAttachment}},
                           .execute = [&](mosaic::gfx::PassContext &) -> mosaic::gfx::VoidResult {
                             exec_order.push_back("UnusedPass");
                             return {};
                           },
                       })
                .has_value());

    REQUIRE(fg.AddPass(mosaic::gfx::GraphPassDesc{
                           .name = "Lighting",
                           .reads = {{.resource_id = gbuffer_albedo,
                                      .access = mosaic::rhi::AccessFlags::ShaderRead,
                                      .layout = mosaic::rhi::ImageLayout::ShaderReadOnly}},
                           .writes = {{.resource_id = swapchain,
                                       .access = mosaic::rhi::AccessFlags::ColorWrite,
                                       .layout = mosaic::rhi::ImageLayout::ColorAttachment}},
                           .execute = [&](mosaic::gfx::PassContext &) -> mosaic::gfx::VoidResult {
                             exec_order.push_back("Lighting");
                             return {};
                           },
                       })
                .has_value());

    REQUIRE(fg.Compile().has_value());

    const auto &compiled = fg.Compiled();
    REQUIRE(compiled.executed_pass_indices.size() == 3u);
    REQUIRE(compiled.culled_pass_indices.size() == 1u);
    CHECK(compiled.culled_pass_indices[0] == 2u);

    mosaic::gfx::PassContext ctx{};
    REQUIRE(fg.Execute(ctx).has_value());
    REQUIRE(exec_order.size() == 3u);
    CHECK(exec_order[0] == "GBuffer");
    CHECK(exec_order[1] == "Decals");
    CHECK(exec_order[2] == "Lighting");
  }

  TEST_CASE("Cycle PassA -> PassB -> PassA is rejected with exact named cycle "
            "error and executes 0 passes") {
    mosaic::gfx::FrameGraph fg;

    const u32 res_a = fg.AddResource(mosaic::gfx::GraphResourceDesc{.name = "ResA"});
    const u32 res_b = fg.AddResource(mosaic::gfx::GraphResourceDesc{.name = "ResB"});

    u32 executed_count = 0u;

    REQUIRE(fg.AddPass(mosaic::gfx::GraphPassDesc{
                           .name = "PassA",
                           .reads = {{.resource_id = res_b}},
                           .writes = {{.resource_id = res_a,
                                       .access = mosaic::rhi::AccessFlags::ColorWrite,
                                       .layout = mosaic::rhi::ImageLayout::ColorAttachment}},
                           .execute = [&](mosaic::gfx::PassContext &) -> mosaic::gfx::VoidResult {
                             ++executed_count;
                             return {};
                           },
                           .side_effect = true,
                       })
                .has_value());

    REQUIRE(fg.AddPass(mosaic::gfx::GraphPassDesc{
                           .name = "PassB",
                           .reads = {{.resource_id = res_a}},
                           .writes = {{.resource_id = res_b,
                                       .access = mosaic::rhi::AccessFlags::ColorWrite,
                                       .layout = mosaic::rhi::ImageLayout::ColorAttachment}},
                           .execute = [&](mosaic::gfx::PassContext &) -> mosaic::gfx::VoidResult {
                             ++executed_count;
                             return {};
                           },
                           .side_effect = true,
                       })
                .has_value());

    const auto compile_res = fg.Compile();
    REQUIRE_FALSE(compile_res.has_value());
    CHECK(compile_res.error().category == mosaic::gfx::ErrorCategory::InvalidArgument);
    CHECK(compile_res.error().message == "FrameGraph cycle detected: PassA -> PassB -> PassA");
    CHECK(fg.Compiled().executed_pass_indices.empty());

    mosaic::gfx::PassContext ctx{};
    const auto exec_res = fg.Execute(ctx);
    CHECK_FALSE(exec_res.has_value());
    CHECK(executed_count == 0u);
  }

  TEST_CASE("Non-overlapping transient resources share alias_slot while "
            "overlapping resources get distinct slots") {
    SUBCASE("Non-overlapping TempA [0..1] and TempB [2..3] share 1 alias slot") {
      mosaic::gfx::FrameGraph fg;

      const u32 temp_a = fg.AddResource(mosaic::gfx::GraphResourceDesc{
          .name = "TempA",
          .width = 1280u,
          .height = 720u,
          .format = mosaic::rhi::Format::R16G16B16A16_FLOAT,
      });
      const u32 temp_b = fg.AddResource(mosaic::gfx::GraphResourceDesc{
          .name = "TempB",
          .width = 1280u,
          .height = 720u,
          .format = mosaic::rhi::Format::R16G16B16A16_FLOAT,
      });
      const u32 swapchain = fg.AddResource(mosaic::gfx::GraphResourceDesc{
          .name = "Swapchain",
          .is_external = true,
          .width = 1280u,
          .height = 720u,
      });

      /* Pass 0 writes TempA. */
      REQUIRE(fg.AddPass(mosaic::gfx::GraphPassDesc{
                             .name = "Pass0",
                             .writes = {{.resource_id = temp_a,
                                         .access = mosaic::rhi::AccessFlags::ColorWrite,
                                         .layout = mosaic::rhi::ImageLayout::ColorAttachment}},
                         })
                  .has_value());

      /* Pass 1 reads TempA and runs before Pass 2. */
      REQUIRE(fg.AddPass(mosaic::gfx::GraphPassDesc{
                             .name = "Pass1",
                             .reads = {{.resource_id = temp_a,
                                        .access = mosaic::rhi::AccessFlags::ShaderRead,
                                        .layout = mosaic::rhi::ImageLayout::ShaderReadOnly}},
                         })
                  .has_value());

      /* Pass 2 writes TempB after Pass 1 finishes with TempA. */
      REQUIRE(fg.AddPass(mosaic::gfx::GraphPassDesc{
                             .name = "Pass2",
                             .writes = {{.resource_id = temp_b,
                                         .access = mosaic::rhi::AccessFlags::ColorWrite,
                                         .layout = mosaic::rhi::ImageLayout::ColorAttachment}},
                             .after_passes = {"Pass1"},
                         })
                  .has_value());

      /* Pass 3 reads TempB and writes external Swapchain. */
      REQUIRE(fg.AddPass(mosaic::gfx::GraphPassDesc{
                             .name = "Pass3",
                             .reads = {{.resource_id = temp_b,
                                        .access = mosaic::rhi::AccessFlags::ShaderRead,
                                        .layout = mosaic::rhi::ImageLayout::ShaderReadOnly}},
                             .writes = {{.resource_id = swapchain,
                                         .access = mosaic::rhi::AccessFlags::ColorWrite,
                                         .layout = mosaic::rhi::ImageLayout::ColorAttachment}},
                         })
                  .has_value());

      REQUIRE(fg.Compile().has_value());

      const auto &compiled = fg.Compiled();
      REQUIRE(compiled.executed_pass_indices.size() == 4u);
      REQUIRE(compiled.resource_lifetimes.size() == 2u);
      CHECK(compiled.alias_slot_count == 1u);

      const auto *lt_a = FindLifetime(compiled, temp_a);
      const auto *lt_b = FindLifetime(compiled, temp_b);
      REQUIRE(lt_a != nullptr);
      REQUIRE(lt_b != nullptr);
      CHECK(lt_a->first_exec_order == 0u);
      CHECK(lt_a->last_exec_order == 1u);
      CHECK(lt_b->first_exec_order == 2u);
      CHECK(lt_b->last_exec_order == 3u);
      CHECK(lt_a->alias_slot == lt_b->alias_slot);
      CHECK(FindLifetime(compiled, swapchain) == nullptr);
    }

    SUBCASE("Overlapping TempA [0..1] and TempB [1..2] require 2 distinct "
            "alias slots") {
      mosaic::gfx::FrameGraph fg;

      const u32 temp_a = fg.AddResource(mosaic::gfx::GraphResourceDesc{.name = "TempA"});
      const u32 temp_b = fg.AddResource(mosaic::gfx::GraphResourceDesc{.name = "TempB"});
      const u32 swapchain =
          fg.AddResource(mosaic::gfx::GraphResourceDesc{.name = "Swapchain", .is_external = true});

      REQUIRE(fg.AddPass(mosaic::gfx::GraphPassDesc{
                             .name = "Pass0",
                             .writes = {{.resource_id = temp_a,
                                         .access = mosaic::rhi::AccessFlags::ColorWrite,
                                         .layout = mosaic::rhi::ImageLayout::ColorAttachment}},
                         })
                  .has_value());

      REQUIRE(fg.AddPass(mosaic::gfx::GraphPassDesc{
                             .name = "Pass1",
                             .reads = {{.resource_id = temp_a,
                                        .access = mosaic::rhi::AccessFlags::ShaderRead,
                                        .layout = mosaic::rhi::ImageLayout::ShaderReadOnly}},
                             .writes = {{.resource_id = temp_b,
                                         .access = mosaic::rhi::AccessFlags::ColorWrite,
                                         .layout = mosaic::rhi::ImageLayout::ColorAttachment}},
                         })
                  .has_value());

      REQUIRE(fg.AddPass(mosaic::gfx::GraphPassDesc{
                             .name = "Pass2",
                             .reads = {{.resource_id = temp_b,
                                        .access = mosaic::rhi::AccessFlags::ShaderRead,
                                        .layout = mosaic::rhi::ImageLayout::ShaderReadOnly}},
                             .writes = {{.resource_id = swapchain,
                                         .access = mosaic::rhi::AccessFlags::ColorWrite,
                                         .layout = mosaic::rhi::ImageLayout::ColorAttachment}},
                         })
                  .has_value());

      REQUIRE(fg.Compile().has_value());

      const auto &compiled = fg.Compiled();
      REQUIRE(compiled.resource_lifetimes.size() == 2u);
      CHECK(compiled.alias_slot_count == 2u);

      const auto *lt_a = FindLifetime(compiled, temp_a);
      const auto *lt_b = FindLifetime(compiled, temp_b);
      REQUIRE(lt_a != nullptr);
      REQUIRE(lt_b != nullptr);
      CHECK(lt_a->first_exec_order == 0u);
      CHECK(lt_a->last_exec_order == 1u);
      CHECK(lt_b->first_exec_order == 1u);
      CHECK(lt_b->last_exec_order == 2u);
      CHECK(lt_a->alias_slot != lt_b->alias_slot);
    }
  }

  TEST_CASE("Execute emits exact per-pass TextureBarrier, BufferBarrier, "
            "BeginPass, and EndPass to IRhiCommandSink") {
    mosaic::gfx::FrameGraph fg;

    const u32 light_buf = fg.AddResource(mosaic::gfx::GraphResourceDesc{
        .name = "LightGridBuffer",
        .kind = mosaic::rhi::ResourceKind::Buffer,
        .is_external = false,
        .buffer_bytes = 65536u,
    });
    const u32 hdr_color = fg.AddResource(mosaic::gfx::GraphResourceDesc{
        .name = "HdrColor",
        .kind = mosaic::rhi::ResourceKind::Texture,
        .is_external = true,
        .width = 1920u,
        .height = 1080u,
        .format = mosaic::rhi::Format::R16G16B16A16_FLOAT,
        .usage = mosaic::rhi::TextureUsage::ColorAttachment,
    });

    REQUIRE(fg.AddPass(mosaic::gfx::GraphPassDesc{
                           .name = "LightCull",
                           .queue = mosaic::rhi::QueueType::Compute,
                           .writes = {{.resource_id = light_buf,
                                       .access = mosaic::rhi::AccessFlags::ShaderWrite,
                                       .layout = mosaic::rhi::ImageLayout::Undefined}},
                       })
                .has_value());

    const mosaic::rhi::PassAttachmentDesc hdr_att{
        .resource_id = hdr_color,
        .load_op = mosaic::rhi::LoadOp::CLEAR,
        .store_op = mosaic::rhi::StoreOp::STORE,
        .layout = mosaic::rhi::ImageLayout::ColorAttachment,
    };

    REQUIRE(fg.AddPass(mosaic::gfx::GraphPassDesc{
                           .name = "ForwardShade",
                           .queue = mosaic::rhi::QueueType::Graphics,
                           .reads = {{.resource_id = light_buf,
                                      .access = mosaic::rhi::AccessFlags::ShaderRead,
                                      .layout = mosaic::rhi::ImageLayout::Undefined}},
                           .writes = {{.resource_id = hdr_color,
                                       .access = mosaic::rhi::AccessFlags::ColorWrite,
                                       .layout = mosaic::rhi::ImageLayout::ColorAttachment}},
                           .attachments = {hdr_att},
                       })
                .has_value());

    REQUIRE(fg.Compile().has_value());

    const auto &compiled = fg.Compiled();
    REQUIRE(compiled.per_pass_barriers.size() == 2u);
    CHECK(compiled.per_pass_barriers[0].buffer_barriers.size() == 1u);
    CHECK(compiled.per_pass_barriers[0].texture_barriers.empty());

    CHECK(compiled.per_pass_barriers[1].buffer_barriers.size() == 1u);
    CHECK(compiled.per_pass_barriers[1].texture_barriers.size() == 1u);

    MockRhiCommandSink sink;
    mosaic::gfx::PassContext ctx{};
    ctx.rhi_sink = &sink;

    REQUIRE(fg.Execute(ctx).has_value());

    /* Verify exact sequence:
       Pass 0 (LightCull): BufferBarrier -> BeginPass -> EndPass
       Pass 1 (ForwardShade): TextureBarrier -> BufferBarrier -> BeginPass ->
       EndPass */
    REQUIRE(sink.events.size() == 7u);
    CHECK(sink.events[0].kind == "BufferBarrier");
    CHECK(sink.events[0].resource_id == light_buf);
    CHECK(sink.events[1].kind == "BeginPass");
    CHECK(sink.events[1].pass_name == "LightCull");
    CHECK(sink.events[2].kind == "EndPass");
    CHECK(sink.events[3].kind == "TextureBarrier");
    CHECK(sink.events[3].resource_id == hdr_color);
    CHECK(sink.events[4].kind == "BufferBarrier");
    CHECK(sink.events[4].resource_id == light_buf);
    CHECK(sink.events[5].kind == "BeginPass");
    CHECK(sink.events[5].pass_name == "ForwardShade");
    CHECK(sink.events[6].kind == "EndPass");

    /* Verify barrier stages, layouts and attachment forwarding. */
    REQUIRE(sink.buffer_barriers.size() == 2u);
    CHECK(sink.buffer_barriers[0].src_stage == mosaic::rhi::PipelineStage::None);
    CHECK(sink.buffer_barriers[0].dst_stage == mosaic::rhi::PipelineStage::Compute);
    CHECK(sink.buffer_barriers[0].dst_access == mosaic::rhi::AccessFlags::ShaderWrite);
    CHECK(sink.buffer_barriers[0].size == 65536u);

    CHECK(sink.buffer_barriers[1].src_stage == mosaic::rhi::PipelineStage::Compute);
    CHECK(sink.buffer_barriers[1].dst_stage == mosaic::rhi::PipelineStage::FragmentShader);
    CHECK(sink.buffer_barriers[1].src_access == mosaic::rhi::AccessFlags::ShaderWrite);
    CHECK(sink.buffer_barriers[1].dst_access == mosaic::rhi::AccessFlags::ShaderRead);

    REQUIRE(sink.texture_barriers.size() == 1u);
    CHECK(sink.texture_barriers[0].resource_id == hdr_color);
    CHECK(sink.texture_barriers[0].src_stage == mosaic::rhi::PipelineStage::None);
    CHECK(sink.texture_barriers[0].dst_stage == mosaic::rhi::PipelineStage::ColorOutput);
    CHECK(sink.texture_barriers[0].old_layout == mosaic::rhi::ImageLayout::Undefined);
    CHECK(sink.texture_barriers[0].new_layout == mosaic::rhi::ImageLayout::ColorAttachment);
    CHECK(sink.texture_barriers[0].dst_access == mosaic::rhi::AccessFlags::ColorWrite);

    REQUIRE(sink.pass_attachments.size() == 2u);
    CHECK(sink.pass_attachments[0].empty());
    REQUIRE(sink.pass_attachments[1].size() == 1u);
    CHECK(sink.pass_attachments[1][0].resource_id == hdr_color);
    CHECK(sink.pass_attachments[1][0].load_op == mosaic::rhi::LoadOp::CLEAR);
    CHECK(sink.pass_attachments[1][0].store_op == mosaic::rhi::StoreOp::STORE);
    CHECK(sink.pass_attachments[1][0].layout == mosaic::rhi::ImageLayout::ColorAttachment);
  }

} /* TEST_SUITE("FrameGraph") */

TEST_CASE("Each reader sees the preceding buffer version at its own pipeline stage") {
  using namespace mosaic::rhi;
  mosaic::gfx::FrameGraph graph;
  const auto id =
      graph.AddResource({.name = "versions", .kind = ResourceKind::Buffer, .buffer_bytes = 64});
  const mosaic::gfx::ResourceUsage write{
      .resource_id = id, .access = AccessFlags::ShaderWrite, .stage = PipelineStage::Compute};
  const mosaic::gfx::ResourceUsage read_vs{
      .resource_id = id, .access = AccessFlags::ShaderRead, .stage = PipelineStage::VertexShader};
  const mosaic::gfx::ResourceUsage read_fs{
      .resource_id = id, .access = AccessFlags::ShaderRead, .stage = PipelineStage::FragmentShader};
  REQUIRE(graph.AddPass({.name = "first", .writes = {write}, .side_effect = true}).has_value());
  REQUIRE(graph.AddPass({.name = "vertex", .reads = {read_vs}, .side_effect = true}).has_value());
  REQUIRE(graph.AddPass({.name = "fragment", .reads = {read_fs}, .side_effect = true}).has_value());
  REQUIRE(graph.AddPass({.name = "second", .writes = {write}, .side_effect = true}).has_value());
  REQUIRE(graph.Compile().has_value());
  const auto &compiled = graph.Compiled();
  const std::vector<u32> expected{0, 1, 2, 3};
  CHECK(compiled.executed_pass_indices == expected);
  REQUIRE(compiled.per_pass_barriers.size() == 4);
  const auto &fragment = compiled.per_pass_barriers[2].buffer_barriers;
  REQUIRE(fragment.size() == 1);
  CHECK((fragment[0].src_stage & PipelineStage::Compute) == PipelineStage::Compute);
  CHECK(fragment[0].dst_stage == PipelineStage::FragmentShader);
  const auto &second = compiled.per_pass_barriers[3].buffer_barriers;
  REQUIRE(second.size() == 1);
  CHECK(second[0].src_stage == (PipelineStage::VertexShader | PipelineStage::FragmentShader));
}

TEST_CASE("Aliased transient resources synchronize against the slot's previous occupant") {
  using namespace mosaic::rhi;
  mosaic::gfx::FrameGraph graph;
  const auto buffer = [&](const char *name) {
    return graph.AddResource({.name = name, .kind = ResourceKind::Buffer, .buffer_bytes = 64});
  };
  const u32 first = buffer("first");
  const u32 second = buffer("second");
  const auto write = [](u32 id) {
    return mosaic::gfx::ResourceUsage{
        .resource_id = id, .access = AccessFlags::ShaderWrite, .stage = PipelineStage::Compute};
  };
  const auto read = [](u32 id) {
    return mosaic::gfx::ResourceUsage{
        .resource_id = id, .access = AccessFlags::ShaderRead, .stage = PipelineStage::VertexShader};
  };
  REQUIRE(graph.AddPass({.name = "a", .writes = {write(first)}, .side_effect = true}).has_value());
  REQUIRE(graph.AddPass({.name = "b", .reads = {read(first)}, .side_effect = true}).has_value());
  REQUIRE(
      graph
          .AddPass(
              {.name = "c", .writes = {write(second)}, .after_passes = {"b"}, .side_effect = true})
          .has_value());
  REQUIRE(graph.Compile().has_value());
  const auto &compiled = graph.Compiled();
  REQUIRE(compiled.alias_slot_count == 1u);

  /* The first occupant follows whatever held the slot in an earlier execution. */
  REQUIRE(compiled.per_pass_barriers[0].buffer_barriers.size() == 1u);
  const auto &wrap = compiled.per_pass_barriers[0].buffer_barriers[0];
  CHECK(wrap.aliasing);
  CHECK(wrap.src_stage == PipelineStage::AllCommands);
  CHECK(wrap.src_access == AccessFlags::MemoryWrite);
  CHECK_FALSE(compiled.per_pass_barriers[1].buffer_barriers[0].aliasing);

  REQUIRE(compiled.per_pass_barriers[2].buffer_barriers.size() == 1u);
  const auto &handover = compiled.per_pass_barriers[2].buffer_barriers[0];
  CHECK(handover.aliasing);
  CHECK(handover.src_stage == (PipelineStage::Compute | PipelineStage::VertexShader));
  CHECK((handover.src_access & AccessFlags::ShaderWrite) == AccessFlags::ShaderWrite);
}

TEST_CASE("Reset forgets the layouts of the previous graph") {
  mosaic::gfx::FrameGraph fg;
  const u32 first =
      fg.AddResource(mosaic::gfx::GraphResourceDesc{.name = "First", .is_external = true});
  REQUIRE(fg.AddPass({.name = "Draw",
                      .writes = {{.resource_id = first,
                                  .access = mosaic::rhi::AccessFlags::ColorWrite,
                                  .layout = mosaic::rhi::ImageLayout::ColorAttachment}}})
              .has_value());
  REQUIRE(fg.Compile().has_value());
  REQUIRE(fg.FinalLayout(first) == mosaic::rhi::ImageLayout::ColorAttachment);

  fg.Reset();
  const u32 next = fg.AddResource(mosaic::gfx::GraphResourceDesc{
      .name = "Next", .initial_layout = mosaic::rhi::ImageLayout::ShaderReadOnly});
  CHECK(fg.FinalLayout(next) == mosaic::rhi::ImageLayout::ShaderReadOnly);
}

TEST_CASE("Sample counts keep transient textures in separate alias slots") {
  using namespace mosaic::rhi;
  mosaic::gfx::FrameGraph graph;
  const u32 single = graph.AddResource({.name = "single", .width = 64, .height = 64});
  const u32 multi = graph.AddResource({.name = "multi", .width = 64, .height = 64, .samples = 4});
  const auto write = [](u32 id) {
    return mosaic::gfx::ResourceUsage{.resource_id = id,
                                      .access = AccessFlags::ColorWrite,
                                      .layout = ImageLayout::ColorAttachment};
  };
  REQUIRE(graph.AddPass({.name = "a", .writes = {write(single)}, .side_effect = true}).has_value());
  REQUIRE(
      graph
          .AddPass(
              {.name = "b", .writes = {write(multi)}, .after_passes = {"a"}, .side_effect = true})
          .has_value());
  REQUIRE(graph.Compile().has_value());
  CHECK(graph.Compiled().alias_slot_count == 2u);
}
