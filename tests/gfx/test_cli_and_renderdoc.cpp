#include <doctest.h>

#include <string>
#include <string_view>

#include <mosaic/app/app.hpp>
#include <mosaic/gfx/frame_graph.hpp>
#include <mosaic/rhi/renderdoc_hook.hpp>

namespace {

struct MockRenderDocApi16 {
  void *slots[27]{};
};

int g_mock_start_calls = 0;
int g_mock_end_calls = 0;
std::string g_dumped_graph;

void MockStartFrameCapture(void *, void *) { ++g_mock_start_calls; }
unsigned int MockEndFrameCapture(void *, void *) {
  ++g_mock_end_calls;
  return 1u;
}
void MockDumpSink(std::string_view line) { g_dumped_graph = std::string(line); }
u64 g_triggered_frame = ~0ull;
void MockTriggerCapture(u64 frame_index) { g_triggered_frame = frame_index; }

} /* namespace */

TEST_CASE("ParseAppCliArgs parses --mosaic-serial, --dump-graphs, and "
          "--capture-frame") {
  mosaic::AppConfig cfg{};
  cfg.worker_threads = 4u;

  const char *argv[] = {"mosaic_game",   "--unknown-flag",  "--mosaic-serial",
                        "--dump-graphs", "--capture-frame", "42"};
  auto res = mosaic::ParseAppCliArgs(6, argv, cfg);
  REQUIRE(res.has_value());
  CHECK(cfg.serial_mode);
  CHECK(cfg.worker_threads == 0u);
  CHECK(cfg.dump_graphs);
  CHECK(cfg.capture_frame == 42u);

  auto app = mosaic::App::Create(cfg);
  REQUIRE(app.has_value());
  CHECK(app->SerialMode());
  CHECK(app->WorkerThreads() == 0u);
  CHECK(app->DumpGraphs());
  CHECK(app->CaptureFrame() == 42u);
  CHECK(app->Shutdown().has_value());
}

TEST_CASE("ParseAppCliArgs handles --capture-frame=N and rejects invalid values") {
  mosaic::AppConfig cfg{};
  const char *argv_eq[] = {"mosaic_game", "--capture-frame=7"};
  REQUIRE(mosaic::ParseAppCliArgs(2, argv_eq, cfg).has_value());
  CHECK(cfg.capture_frame == 7u);

  const char *argv_missing[] = {"mosaic_game", "--capture-frame"};
  CHECK_FALSE(mosaic::ParseAppCliArgs(2, argv_missing, cfg).has_value());

  const char *argv_neg[] = {"mosaic_game", "--capture-frame", "-1"};
  CHECK_FALSE(mosaic::ParseAppCliArgs(3, argv_neg, cfg).has_value());

  const char *argv_bad[] = {"mosaic_game", "--capture-frame=abc"};
  CHECK_FALSE(mosaic::ParseAppCliArgs(2, argv_bad, cfg).has_value());
}

TEST_CASE("RenderDocHook unattached no-op, ScopedFrameCapture bracketing, FrameGraph hooks") {
  mosaic::rhi::RenderDocHook unattached = mosaic::rhi::RenderDocHook::TryAttach();
  CHECK_FALSE(unattached.IsAttached());
  CHECK_FALSE(unattached.BeginFrameCapture());
  CHECK_FALSE(unattached.EndFrameCapture());
  CHECK(unattached.CaptureCount() == 0u);

  g_mock_start_calls = 0;
  g_mock_end_calls = 0;
  g_dumped_graph.clear();
  MockRenderDocApi16 mock_api{};
  mock_api.slots[19] = reinterpret_cast<void *>(&MockStartFrameCapture);
  mock_api.slots[21] = reinterpret_cast<void *>(&MockEndFrameCapture);

  mosaic::rhi::RenderDocHook hook = mosaic::rhi::RenderDocHook::AttachRawApi(&mock_api);
  REQUIRE(hook.IsAttached());

  {
    const mosaic::rhi::ScopedFrameCapture none(nullptr);
    CHECK_FALSE(none.IsCapturing());
    const mosaic::rhi::ScopedFrameCapture idle(&unattached);
    CHECK_FALSE(idle.IsCapturing());
  }
  {
    const mosaic::rhi::ScopedFrameCapture capture(&hook);
    CHECK(capture.IsCapturing());
    CHECK(g_mock_start_calls == 1);
    CHECK(g_mock_end_calls == 0);
  }
  CHECK(g_mock_end_calls == 1);
  CHECK(hook.CaptureCount() == 1u);

  mosaic::gfx::FrameGraphConfig fg_cfg{};
  fg_cfg.dump_graphs = true;
  fg_cfg.capture_frame = 2u;

  mosaic::gfx::FrameGraph fg(fg_cfg);
  mosaic::gfx::GraphResourceDesc rt{};
  rt.name = "color_rt";
  rt.kind = mosaic::rhi::ResourceKind::Texture;
  rt.is_external = true;
  rt.width = 640u;
  rt.height = 360u;
  const u32 rt_id = fg.AddResource(rt);

  int executed = 0;
  mosaic::gfx::GraphPassDesc pass{};
  pass.name = "main_pass";
  pass.queue = mosaic::rhi::QueueType::Graphics;
  pass.writes = {mosaic::gfx::ResourceUsage{.resource_id = rt_id,
                                            .access = mosaic::rhi::AccessFlags::ColorWrite,
                                            .layout = mosaic::rhi::ImageLayout::ColorAttachment,
                                            .stage = mosaic::rhi::PipelineStage::ColorOutput}};
  pass.side_effect = true;
  pass.execute = [&](mosaic::gfx::PassContext &) -> mosaic::VoidResult {
    ++executed;
    return {};
  };
  REQUIRE(fg.AddPass(std::move(pass)).has_value());
  REQUIRE(fg.Compile().has_value());

  mosaic::gfx::FrameDebugHooks hooks{};
  hooks.dump_graphs = true;
  hooks.capture_frame = 2u;
  hooks.dump_graph_sink = &MockDumpSink;

  hooks.trigger_capture = &MockTriggerCapture;

  mosaic::gfx::PassContext ctx1{};
  ctx1.frame_index = 1u;
  REQUIRE(fg.Execute(ctx1, &hooks).has_value());
  CHECK(g_triggered_frame == ~0ull);
  CHECK_FALSE(g_dumped_graph.empty());

  mosaic::gfx::PassContext ctx2{};
  ctx2.frame_index = 2u;
  g_dumped_graph.clear();
  REQUIRE(fg.Execute(ctx2, &hooks).has_value());
  CHECK(g_dumped_graph.empty()); /* the same graph is not dumped again */
  CHECK(g_triggered_frame == 2u);
  CHECK(executed == 2);
}
