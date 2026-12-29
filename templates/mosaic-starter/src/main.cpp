#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>

#include <mosaic/app/app.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/base/json.hpp>

int main(int argc, char **argv) {
  const std::filesystem::path root =
      (argc > 1) ? std::filesystem::path(argv[1]) : std::filesystem::current_path();
  const auto root_u8 = root.u8string();
  const std::string root_utf8(root_u8.begin(), root_u8.end());

  auto app_res = mosaic::App::Create(mosaic::AppConfig{
      .worker_threads = 0,
      .app_root = root_utf8,
      .target_fps = 60.0,
  });
  if (!app_res) {
    std::fprintf(stderr, "App::Create failed: %s\n", app_res.error().message.c_str());
    return 1;
  }
  mosaic::App app = std::move(*app_res);

  mosaic::Assets assets;
  const auto pack_u8 = (root / "content" / "base").u8string();
  const std::string pack_utf8(pack_u8.begin(), pack_u8.end());
  if (auto r = assets.MountPack(pack_utf8); !r) {
    std::fprintf(stderr, "MountPack failed: %s\n", r.error().message.c_str());
    return 1;
  }

  auto cfg_text = assets.ReadText("config/game.json");
  if (!cfg_text) {
    std::fprintf(stderr, "ReadText failed: %s\n", cfg_text.error().message.c_str());
    return 1;
  }
  auto cfg = mosaic::JsonValue::Parse(*cfg_text);
  if (!cfg || !cfg->IsObject()) {
    std::fprintf(stderr, "Invalid config/game.json\n");
    return 1;
  }
  const auto title_node = cfg->Find("title");
  if (!title_node) {
    std::fprintf(stderr, "Missing title in config/game.json\n");
    return 1;
  }
  auto title = title_node->AsString();
  if (!title) {
    std::fprintf(stderr, "Invalid title in config/game.json\n");
    return 1;
  }

  int ticks = 0;
  if (auto r = app.MainSchedule().AddStage("update"); !r) {
    std::fprintf(stderr, "AddStage failed: %s\n", r.error().message.c_str());
    return 1;
  }
  if (auto r = app.MainSchedule().AddSystem("update", "tick",
                                            [&ticks](mosaic::App &) -> mosaic::VoidResult {
                                              ++ticks;
                                              return {};
                                            });
      !r) {
    std::fprintf(stderr, "AddSystem failed: %s\n", r.error().message.c_str());
    return 1;
  }
  if (auto r = app.MainSchedule().Compile(); !r) {
    std::fprintf(stderr, "Schedule compile failed: %s\n", r.error().message.c_str());
    return 1;
  }
  for (int i = 0; i < 3; ++i) {
    if (auto r = app.StepFixed(1.0 / 60.0); !r) {
      std::fprintf(stderr, "StepFixed failed: %s\n", r.error().message.c_str());
      return 1;
    }
  }
  if (auto r = app.Shutdown(); !r) {
    std::fprintf(stderr, "Shutdown failed: %s\n", r.error().message.c_str());
    return 1;
  }

  std::printf("mosaic_starter passed: title=\"%.*s\", ticks=%d, clean shutdown.\n",
              static_cast<int>(title->size()), title->data(), ticks);
  return 0;
}
