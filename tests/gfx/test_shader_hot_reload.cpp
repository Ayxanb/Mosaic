#include <doctest.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <system_error>
#include <vector>

#include <mosaic/gfx/pass.hpp>
#include <mosaic/gfx/shader_hot_reload.hpp>
#include <mosaic/platform/filesystem.hpp>
#include <mosaic/platform/process.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace {

using namespace mosaic;
using namespace mosaic::gfx;

struct ScopedTempDir {
  std::filesystem::path path;

  ScopedTempDir() {
    static std::atomic<u64> counter{0u};
    const u64 id = counter.fetch_add(1u, std::memory_order_relaxed);
    std::error_code ec;
    const auto base = std::filesystem::temp_directory_path(ec);
    path = base / ("mosaic_shader_hot_reload_test_" + std::to_string(id));
    std::filesystem::remove_all(path, ec);
    std::filesystem::create_directories(path, ec);
  }

  ~ScopedTempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

[[maybe_unused]] std::vector<std::byte> MakeMinimalValidSpirv() {
  const std::array<u32, 5> words = {
      0x07230203u, 0x00010500u, 0u, 1u, 0u,
  };
  std::vector<std::byte> bytes(words.size() * sizeof(u32));
  std::memcpy(bytes.data(), words.data(), bytes.size());
  return bytes;
}

[[maybe_unused]] std::unique_ptr<rhi::RhiDevice> CreateTestDevice() {
  auto dev_res = rhi::RhiDevice::Create({.presentation_window = {}, .validation = false});
  if (!dev_res) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
    REQUIRE_MESSAGE(dev_res.has_value(),
                    "Null RHI RhiDevice::Create failed: ", dev_res.error().message);
#else
    MESSAGE("Skipping shader hot-reload test (no RHI device available): ", dev_res.error().message);
#endif
    return nullptr;
  }
  return std::move(*dev_res);
}

#if defined(MOSAIC_HAS_FILE_WATCHER)

TEST_CASE("ShaderHotReloader rejects missing, empty, unaligned, and corrupt "
          "SPIR-V files") {
  auto device = CreateTestDevice();
  if (!device) {
    return;
  }

  ScopedTempDir tmp;
  ShaderHotReloader reloader;
  std::vector<ShaderSubscription> subscriptions;
  REQUIRE(reloader.WatchDirectory(tmp.path).has_value());

  u32 callback_count = 0u;
  auto track_cb = [&](const ShaderReloadEvent &) -> bool {
    ++callback_count;
    return true;
  };

  /* Unregistered filename must fail without invoking callbacks. */
  {
    auto res = reloader.ReloadFileNow(*device, "unregistered");
    CHECK_FALSE(res.has_value());
    CHECK(res.error().category == ErrorCategory::InvalidArgument);
    CHECK_FALSE(res.error().message.empty());
    CHECK(callback_count == 0u);
    CHECK(reloader.TotalReloads() == 0u);
  }

  /* Missing file must fail without invoking callback. */
  subscriptions.push_back(reloader.Subscribe("missing.vert", rhi::ShaderStage::Vertex, track_cb));
  {
    auto res = reloader.ReloadFileNow(*device, "missing.vert");
    CHECK_FALSE(res.has_value());
    CHECK_FALSE(res.error().message.empty());
    CHECK(callback_count == 0u);
    CHECK(reloader.TotalReloads() == 0u);
  }

  /* Empty file must fail without invoking callback. */
  const std::filesystem::path empty_path = tmp.path / "empty.frag.spv";
  REQUIRE(platform::fs::WriteFile(empty_path, std::span<const std::byte>{}).has_value());
  subscriptions.push_back(reloader.Subscribe("empty.frag", rhi::ShaderStage::Fragment, track_cb));
  {
    auto res = reloader.ReloadFileNow(*device, "empty.frag");
    CHECK_FALSE(res.has_value());
    CHECK(res.error().category == ErrorCategory::InvalidArgument);
    CHECK_FALSE(res.error().message.empty());
    CHECK(callback_count == 0u);
    CHECK(reloader.TotalReloads() == 0u);
  }

  /* Unaligned (non-multiple of 4 bytes) payload must fail. */
  const std::array<std::byte, 6> unaligned = {
      std::byte{0x03}, std::byte{0x02}, std::byte{0x23},
      std::byte{0x07}, std::byte{0x00}, std::byte{0x01},
  };
  REQUIRE(platform::fs::WriteFile(tmp.path / "unaligned.comp.spv", unaligned).has_value());
  subscriptions.push_back(
      reloader.Subscribe("unaligned.comp", rhi::ShaderStage::Compute, track_cb));
  {
    auto res = reloader.ReloadFileNow(*device, "unaligned.comp");
    CHECK_FALSE(res.has_value());
    CHECK(res.error().category == ErrorCategory::InvalidArgument);
    CHECK_FALSE(res.error().message.empty());
    CHECK(callback_count == 0u);
    CHECK(reloader.TotalReloads() == 0u);
  }

  /* Wrong SPIR-V magic word must fail. */
  const std::array<u32, 5> bad_magic = {
      0xDEADBEEFu, 0x00010500u, 0u, 1u, 0u,
  };
  std::vector<std::byte> bad_bytes(bad_magic.size() * sizeof(u32));
  std::memcpy(bad_bytes.data(), bad_magic.data(), bad_bytes.size());
  REQUIRE(platform::fs::WriteFile(tmp.path / "corrupt.frag.spv", bad_bytes).has_value());
  subscriptions.push_back(reloader.Subscribe("corrupt.frag", rhi::ShaderStage::Fragment, track_cb));
  {
    auto res = reloader.ReloadFileNow(*device, "corrupt.frag");
    CHECK_FALSE(res.has_value());
    CHECK(res.error().category == ErrorCategory::InvalidArgument);
    CHECK_FALSE(res.error().message.empty());
    CHECK(callback_count == 0u);
    CHECK(reloader.TotalReloads() == 0u);
  }
}

TEST_CASE("ShaderHotReloader invokes callback on valid SPIR-V and preserves "
          "ownership when accepted") {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
  auto device = CreateTestDevice();
  if (!device) {
    return;
  }

  ScopedTempDir tmp;
  const std::vector<std::byte> valid_spv = MakeMinimalValidSpirv();
  REQUIRE(platform::fs::WriteFile(tmp.path / "mesh.frag.spv", valid_spv).has_value());

  ShaderHotReloader reloader;
  std::vector<ShaderSubscription> subscriptions;
  REQUIRE(reloader.WatchDirectory(tmp.path).has_value());

  u32 callback_count = 0u;
  std::string seen_name;
  rhi::ShaderStage seen_stage = rhi::ShaderStage::Vertex;
  rhi::ShaderHandle owned_shader{};

  subscriptions.push_back(reloader.Subscribe("mesh.frag", rhi::ShaderStage::Fragment,
                                             [&](const ShaderReloadEvent &ev) -> bool {
                                               ++callback_count;
                                               seen_name = ev.name;
                                               seen_stage = ev.stage;
                                               owned_shader = ev.new_shader;
                                               return true;
                                             }));

  auto res = reloader.ReloadFileNow(*device, "mesh.frag");
  REQUIRE(res.has_value());
  CHECK(*res);
  CHECK(callback_count == 1u);
  CHECK(seen_name == "mesh.frag");
  CHECK(seen_stage == rhi::ShaderStage::Fragment);
  CHECK(static_cast<bool>(owned_shader));
  CHECK(reloader.TotalReloads() == 1u);

  /* Ownership was transferred to the caller, so destroying the handle now
   * must succeed. */
  CHECK(device->Destroy(owned_shader).has_value());
#else
  MESSAGE("Skipping synthetic 5-word SPIR-V reload on real Vulkan RHI");
#endif
}

TEST_CASE("ShaderHotReloader auto-destroys shader when callback returns "
          "false") {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
  auto device = CreateTestDevice();
  if (!device) {
    return;
  }

  ScopedTempDir tmp;
  const std::vector<std::byte> valid_spv = MakeMinimalValidSpirv();
  REQUIRE(platform::fs::WriteFile(tmp.path / "cull.comp.spv", valid_spv).has_value());

  ShaderHotReloader reloader;
  std::vector<ShaderSubscription> subscriptions;
  REQUIRE(reloader.WatchDirectory(tmp.path).has_value());

  u32 callback_count = 0u;
  rhi::ShaderHandle rejected_shader{};

  subscriptions.push_back(reloader.Subscribe("cull.comp", rhi::ShaderStage::Compute,
                                             [&](const ShaderReloadEvent &ev) -> bool {
                                               ++callback_count;
                                               rejected_shader = ev.new_shader;
                                               return false;
                                             }));

  auto res = reloader.ReloadFileNow(*device, "cull.comp");
  REQUIRE(res.has_value());
  CHECK_FALSE(*res);
  CHECK(callback_count == 1u);
  CHECK(static_cast<bool>(rejected_shader));
  CHECK(reloader.TotalReloads() == 0u);

  /* ShaderHotReloader already destroyed rejected_shader, so a second Destroy
   * must fail on the RHI handle table. */
  CHECK_FALSE(device->Destroy(rejected_shader).has_value());
#else
  MESSAGE("Skipping synthetic 5-word SPIR-V auto-destroy on real Vulkan RHI");
#endif
}

TEST_CASE("ShaderHotReloader WatchDirectory validation, PollAndReload, and "
          "Clear") {
  auto device = CreateTestDevice();
  if (!device) {
    return;
  }

  ScopedTempDir tmp;
  ShaderHotReloader reloader;
  std::vector<ShaderSubscription> subscriptions;

  /* Watching a non-existent directory must fail cleanly. */
  auto bad_watch = reloader.WatchDirectory(tmp.path / "does_not_exist");
  CHECK_FALSE(bad_watch.has_value());
  CHECK(bad_watch.error().category == ErrorCategory::FileNotFound);
  CHECK_FALSE(bad_watch.error().message.empty());

  REQUIRE(reloader.WatchDirectory(tmp.path).has_value());

  reloader.SetDebounceSeconds(0.05f);
  CHECK(reloader.PollAndReload(*device, 0.016f) == 0u);

#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
  const std::vector<std::byte> valid_spv = MakeMinimalValidSpirv();
  REQUIRE(platform::fs::WriteFile(tmp.path / "sky.vert.spv", valid_spv).has_value());

  rhi::ShaderHandle kept{};
  subscriptions.push_back(reloader.Subscribe("sky.vert", rhi::ShaderStage::Vertex,
                                             [&](const ShaderReloadEvent &ev) -> bool {
                                               kept = ev.new_shader;
                                               return true;
                                             }));

  auto reload_res = reloader.ReloadFileNow(*device, "sky.vert");
  REQUIRE(reload_res.has_value());
  CHECK(*reload_res);
  CHECK(reloader.TotalReloads() == 1u);
  REQUIRE(device->Destroy(kept).has_value());
#endif

  reloader.Clear();
  CHECK(reloader.TotalReloads() == 0u);
  CHECK_FALSE(reloader.ReloadFileNow(*device, "sky.vert").has_value());
}

TEST_CASE("ShaderHotReloader hands each subscriber its own module until its token goes") {
  auto device = CreateTestDevice();
  if (!device) {
    return;
  }
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
  ScopedTempDir tmp;
  REQUIRE(platform::fs::WriteFile(tmp.path / "a.frag.spv", MakeMinimalValidSpirv()).has_value());
  auto reloader = std::make_unique<ShaderHotReloader>();
  REQUIRE(reloader->WatchDirectory(tmp.path).has_value());

  std::vector<rhi::ShaderHandle> seen;
  const auto take = [&](const ShaderReloadEvent &event) {
    seen.push_back(event.new_shader);
    return true;
  };
  ShaderSubscription first = reloader->Subscribe("a.frag", rhi::ShaderStage::Fragment, take);
  ShaderSubscription second = reloader->Subscribe("a.frag", rhi::ShaderStage::Fragment, take);
  REQUIRE(reloader->ReloadFileNow(*device, "a.frag").has_value());
  REQUIRE(seen.size() == 2u);
  CHECK_FALSE(seen[0] == seen[1]);
  CHECK(reloader->TotalReloads() == 1u);

  first = std::move(second); /* drops the first callback, keeps the second */
  REQUIRE(reloader->ReloadFileNow(*device, "a.frag").has_value());
  CHECK(seen.size() == 3u);
  first.Reset();
  CHECK_FALSE(reloader->ReloadFileNow(*device, "a.frag").has_value());
  for (const rhi::ShaderHandle shader : seen) {
    CHECK(device->Destroy(shader).has_value());
  }

  ShaderSubscription outlives = reloader->Subscribe("a.frag", rhi::ShaderStage::Fragment, take);
  reloader.reset();
  outlives.Reset();
#endif
}

TEST_CASE("Callbacks may unsubscribe, subscribe and clear the reloader during a dispatch") {
  auto device = CreateTestDevice();
  if (!device) {
    return;
  }
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
  ScopedTempDir tmp;
  const auto path = tmp.path / "a.frag.spv";
  REQUIRE(platform::fs::WriteFile(path, MakeMinimalValidSpirv()).has_value());
  const std::string file(PathArg(std::filesystem::path(path).replace_extension()).Utf8());
  ShaderHotReloader reloader;

  u32 later_calls = 0u;
  ShaderSubscription self;
  ShaderSubscription later;
  ShaderSubscription added;
  /* Declining leaves the module with the reloader, which destroys it. */
  self = reloader.Subscribe(file, rhi::ShaderStage::Fragment, [&](const ShaderReloadEvent &) {
    self.Reset();
    later.Reset();
    added = reloader.Subscribe(file, rhi::ShaderStage::Fragment, [&](const ShaderReloadEvent &) {
      reloader.Clear();
      return false;
    });
    return false;
  });
  later = reloader.Subscribe(file, rhi::ShaderStage::Fragment, [&](const ShaderReloadEvent &) {
    ++later_calls;
    return false;
  });

  REQUIRE(reloader.ReloadFileNow(*device, file).has_value());
  CHECK(later_calls == 0u);
  REQUIRE(reloader.ReloadFileNow(*device, file).has_value());
  CHECK_FALSE(reloader.ReloadFileNow(*device, file).has_value());
#endif
}

TEST_CASE("Without rules, WatchSources recooks what the sidecars say and somebody subscribed to") {
  ScopedTempDir tmp;
  const std::string dir = tmp.path.generic_string();
  ShaderHotReloader reloader;
  const ShaderRecompileConfig config{
      .source_dir = dir, .output_dir = dir, .cook = platform::GetExecutablePath()};
  CHECK_FALSE(reloader.WatchSources(config).has_value());

  const auto write = [&](const char *name, std::string_view text) {
    REQUIRE(platform::fs::WriteTextFile(tmp.path / name, text).has_value());
  };
  write("lit.slang", "new");
  write("lit.vertex.spv.json", R"({"source": "lit.slang", "entry_points": [{"name": "vsMain"}]})");
  write("lit.fragment.spv.json", R"({"source": "lit.slang", "entry_points": [{"name": "fs"}]})");
  write("other.compute.spv.json", R"({"source": "gone.slang", "entry_points": [{"name": "cs"}]})");
  write("by_hand.vertex.spv.json", R"({"entry_points": [{"name": "main"}]})");
  REQUIRE(reloader.WatchSources(config).has_value());

  const auto subscription = reloader.Subscribe("lit.vertex", rhi::ShaderStage::Vertex,
                                               [](const ShaderReloadEvent &) { return false; });
  /* An include: every subscribed shader, so not the one whose source is gone. */
  CHECK(reloader.Recompile("common.slang").has_value());
  CHECK(platform::fs::Exists(tmp.path / "lit.vertex.spv"));
  CHECK_FALSE(platform::fs::Exists(tmp.path / "lit.fragment.spv"));
}

TEST_CASE("ShaderHotReloader recompiles through mosaic-cook and reports failures") {
  ScopedTempDir tmp;
  const std::string cook = platform::GetExecutablePath();
  REQUIRE_FALSE(cook.empty());
  REQUIRE(platform::fs::WriteTextFile(tmp.path / "good.slang", "new").has_value());

  const std::string dir = tmp.path.generic_string();
#if defined(_WIN32)
  {
    const std::filesystem::path bat = tmp.path / "cook.bat";
    REQUIRE(platform::fs::WriteTextFile(bat, "@exit /b 0\r\n").has_value());
    ShaderHotReloader bat_reloader;
    REQUIRE(bat_reloader
                .WatchSources({.source_dir = dir,
                               .output_dir = dir,
                               .cook = bat.string(),
                               .rules = {{"good.slang", "good", rhi::ShaderStage::Vertex, "main"}}})
                .has_value());
    const auto refused = bat_reloader.Recompile("good.slang");
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().category == ErrorCategory::InvalidArgument);
  }
#endif

  ShaderHotReloader reloader;
  ShaderRecompileConfig config{.source_dir = dir,
                               .output_dir = dir,
                               .cook = cook,
                               .rules = {{"good.slang", "good", rhi::ShaderStage::Vertex, "main"},
                                         {"bad.slang", "bad", rhi::ShaderStage::Vertex, "main"}}};
  REQUIRE(reloader.WatchSources(std::move(config)).has_value());
  REQUIRE(platform::fs::WriteTextFile(tmp.path / "bad.vertex.spv", "old").has_value());

  CHECK(reloader.Recompile("good.slang").has_value());
  CHECK(platform::fs::Exists(tmp.path / "good.vertex.spv"));

  const auto failed = reloader.Recompile("bad.slang");
  REQUIRE_FALSE(failed.has_value());
  CHECK(failed.error().message.contains("bad.slang"));
  std::string kept;
  REQUIRE(platform::fs::ReadTextFile(tmp.path / "bad.vertex.spv", &kept).has_value());
  CHECK(kept == "old");
}

#endif

} /* namespace */
