/* A headless dedicated server. Zone data is streamed in on the job system and cached, movers are
   simulated on a fixed step and indexed for interest queries, a checkpoint is rolled back and
   replayed to show that the simulation is deterministic, and the game rules live in a module that
   is reloaded when it is rebuilt.

     mosaic_dedicated_server [--rules <library>] [--max-frames N] */

#include <charconv>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <mosaic/app/app.hpp>
#include <mosaic/app/runtime_host.hpp>
#include <mosaic/assets/asset_cache.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/async_asset_loader.hpp>
#include <mosaic/core/cvar.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/modules/hot_reload.hpp>
#include <mosaic/platform/process.hpp>
#include <mosaic/serialize/hot_reload_binding.hpp>
#include <mosaic/serialize/type_registry.hpp>
#include <mosaic/serialize/world_serializer.hpp>
#include <mosaic/spatial/bvh.hpp>

#include "components.hpp"

namespace {

using namespace mosaic;
namespace fs = std::filesystem;

struct Zone {
  struct Spawn {
    glm::vec3 position{0.0f};
    glm::vec3 velocity{0.0f};
  };
  std::vector<Spawn> spawns;
};
struct ZoneTag {};

/* One "x y z vx vy vz" per line; lines starting with '#' are comments. */
Result<Zone> ParseZone(std::string_view text) {
  Zone zone;
  while (!text.empty()) {
    const std::size_t end = text.find('\n');
    std::string_view line = text.substr(0, end);
    text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1u);
    if (line.empty() || line.front() == '#')
      continue;
    f32 values[6]{};
    for (f32 &value : values) {
      while (!line.empty() && line.front() == ' ')
        line.remove_prefix(1u);
      const auto [next, error] = std::from_chars(line.data(), line.data() + line.size(), value);
      if (error != std::errc{})
        return std::unexpected(Error{ErrorCategory::ParseFailure, "Malformed zone line"});
      line.remove_prefix(static_cast<std::size_t>(next - line.data()));
    }
    zone.spawns.push_back({{values[0], values[1], values[2]}, {values[3], values[4], values[5]}});
  }
  return zone;
}

class MoveSystem final : public ecs::System {
public:
  ecs::SystemDescription Describe() const override {
    return {.name = "server.move",
            .reads = ecs::ComponentIds<server::Velocity>(),
            .writes = ecs::ComponentIds<ecs::TransformComponent>()};
  }
  void Execute(ecs::SystemContext &context) override {
    for (auto [entity, transform, velocity] :
         context.world->View<ecs::TransformComponent, const server::Velocity>()) {
      transform.position += velocity.value * context.dt;
      transform.dirty = true;
    }
  }
};

struct Server {
  Assets assets{};
  assets::AssetCache<ZoneTag, Zone> zones{};
  assets::AsyncAssetLoader loader{};
  serialize::TypeRegistry types{};
  ecs::EcsRuntime ecs{};
  spatial::DynamicBvh interest{};
  ShadowCopyModuleLoader rules{};

  fs::path content{};
  std::string rules_path{};
  fs::file_time_type rules_time{};
  std::shared_ptr<cvar::ICVar> checkpoint_ticks{};
  std::shared_ptr<cvar::ICVar> interest_radius{};

  u32 zones_pending = 0u;
  u64 ticks = 0u; /* simulated since the last checkpoint cycle began */
  std::vector<u8> checkpoint{};
  std::vector<u8> expected{};
  bool replay_matched = false;

  VoidResult RegisterSettings(App &app) {
    cvar::CVarRegistry &settings = *app.Query<cvar::CVarRegistry>();
    MOSAIC_TRY(settings.Register<u32>("server.checkpoint_ticks", "Ticks replayed after a rollback",
                                      "Server", 60u, 1u, 3600u,
                                      cvar::CVarFlags::Save | cvar::CVarFlags::Clamp));
    MOSAIC_TRY(settings.Register<f32>("server.interest_radius", "Radius of the observer's view",
                                      "Server", 16.0f, 0.0f, 1000.0f,
                                      cvar::CVarFlags::Save | cvar::CVarFlags::Clamp));
    if (auto loaded = settings.LoadFromFile(content / "server.json");
        !loaded && loaded.error().category != ErrorCategory::FileNotFound)
      return loaded;
    checkpoint_ticks = settings.Find("server.checkpoint_ticks");
    interest_radius = settings.Find("server.interest_radius");
    return {};
  }

  void Spawn(const Zone &zone) {
    ecs::World &world = ecs.GetWorld();
    for (const Zone::Spawn &spawn : zone.spawns) {
      const ecs::Entity entity = world.Create();
      ecs::AddTransform(world, entity).position = spawn.position;
      world.Add<server::Velocity>(entity).value = spawn.velocity;
    }
  }

  void RequestZone(RuntimeHost &host, std::string path, assets::LoadPriority priority) {
    ++zones_pending;
    (void)loader.RequestTyped<Zone>(
        std::move(path),
        [this](std::string_view file) -> Result<Zone> {
          MOSAIC_TRY_ASSIGN(const std::string text, assets.ReadText(file));
          return ParseZone(text);
        },
        [this, &host](std::string_view file, Result<Zone> loaded) {
          /* The loader delivers; the cache owns. */
          const auto handle =
              zones.GetOrLoad(file, [&loaded](std::string_view) { return std::move(loaded); });
          if (!handle) {
            std::fprintf(stderr, "[server] %s: %s\n", std::string(file).c_str(),
                         handle.error().message.c_str());
            host.RequestExit(1);
            return;
          }
          Spawn(*zones.Get(*handle));
          --zones_pending;
        },
        priority);
  }

  /* Loads the rules, or swaps them in again after a rebuild. */
  VoidResult LoadRules(App &app) {
    std::error_code error;
    const auto written = fs::last_write_time(PathFromUtf8<fs::path>(rules_path), error);
    if (error || written == rules_time)
      return {};
    rules_time = written;
    ticks = 0u; /* new rules, new reference */
    return rules.LoadOrReload(rules_path, &app);
  }

  void UpdateInterest() {
    for (auto [entity, transform] : ecs.GetWorld().View<const ecs::TransformComponent>()) {
      const u64 id = (static_cast<u64>(entity.index) << 32u) | entity.version;
      interest.Insert(id, {.min = transform.position - 0.5f, .max = transform.position + 0.5f});
    }
  }

  [[nodiscard]] std::vector<u8> Snapshot() {
    std::vector<u8> blob;
    serialize::SaveWorldToBlob(ecs.GetWorld(), types, blob);
    return blob;
  }

  /* Takes a checkpoint, runs on, rolls back to it and runs the same ticks again: the two runs
     must end in the same bytes. */
  VoidResult CheckReplay() {
    const u64 window = static_cast<u64>(checkpoint_ticks->AsF64());
    if (++ticks == 1u) {
      checkpoint = Snapshot();
    } else if (ticks == 1u + window) {
      expected = Snapshot();
      ecs.GetWorld().Clear();
      interest.Clear();
      MOSAIC_TRY(serialize::LoadWorldFromBlob(ecs.GetWorld(), types, checkpoint));
    } else if (ticks == 1u + 2u * window) {
      replay_matched = Snapshot() == expected;
      if (!replay_matched)
        return std::unexpected(
            Error{ErrorCategory::InvalidArgument, "The replay diverged from the first run"});
      std::printf("[server] replayed %llu ticks from the checkpoint, identical\n",
                  static_cast<unsigned long long>(window));
    }
    return {};
  }

  VoidResult OnInit(RuntimeHost &host) {
    App &app = host.GetApp();
    content = PathFromUtf8<fs::path>(platform::GetExecutablePath()).parent_path() / "content" /
              "dedicated_server";
    const PathArg pack(content);
    MOSAIC_TRY(assets.MountPack(pack.Utf8()));
    MOSAIC_TRY(RegisterSettings(app));
    MOSAIC_TRY(types.Register<server::Velocity>("server.velocity", "Velocity", "Server"));
    MOSAIC_TRY(ecs.RegisterSystem(std::make_unique<MoveSystem>()));
    MOSAIC_TRY(ecs.AttachTo(app));
    MOSAIC_TRY(app.Provide(&ecs));

    loader.Initialize();
    RequestZone(host, "zones/outskirts.zone", assets::LoadPriority::Background);
    RequestZone(host, "zones/core.zone", assets::LoadPriority::Critical);

    if (!rules_path.empty()) {
      MOSAIC_TRY(serialize::BindEcsHotReload(rules, ecs, types, app.AllocateModuleId()));
      MOSAIC_TRY(LoadRules(app));
      if (!rules.IsLoaded())
        return std::unexpected(Error{ErrorCategory::FileNotFound, "No rules at " + rules_path});
    }
    return {};
  }

  void OnUpdate(RuntimeHost &host, const RuntimeFrameState &frame) {
    loader.PollCompletions();
    if (zones_pending != 0u)
      return;

    VoidResult result = CheckReplay();
    if (result && !rules_path.empty() && frame.frame_index % 30u == 0u) {
      /* A rebuild that fails to load is reported and the running rules stay. */
      if (auto reloaded = LoadRules(host.GetApp()); !reloaded)
        std::fprintf(stderr, "[server] %s\n", reloaded.error().message.c_str());
    }
    if (!result) {
      std::fprintf(stderr, "[server] %s\n", result.error().message.c_str());
      host.RequestExit(1);
      return;
    }
    UpdateInterest();
  }

  void OnShutdown(RuntimeHost &host) {
    u32 visible = 0u;
    if (interest_radius) {
      interest.QuerySphere(glm::vec3(0.0f), static_cast<f32>(interest_radius->AsF64()),
                           [&visible](u64) { ++visible; });
    }
    std::printf("[server] %u of %zu movers in the observer's view\n", visible, interest.Count());
    loader.Shutdown();
    rules.Unload(&host.GetApp());
    if (!replay_matched) {
      std::fprintf(stderr, "[server] stopped before the replay check finished\n");
      host.RequestExit(1);
    }
  }
};

} /* namespace */

int main(int argc, char **argv) {
  RuntimeHostConfig config{};
  config.title = "Mosaic - Dedicated Server";
  config.headless = true;
  config.default_log_file = false; /* stdout is the log of a server under a supervisor */
  config.target_fps = 60.0;
  config.max_frames = 600u;

  Server server{};
  for (int i = 1; i + 1 < argc; ++i) {
    if (std::string_view(argv[i]) == "--rules")
      server.rules_path = argv[i + 1];
  }

  RuntimeHostCallbacks callbacks{};
  callbacks.on_init = [&server](RuntimeHost &host) { return server.OnInit(host); };
  callbacks.on_update = [&server](RuntimeHost &host, const RuntimeFrameState &frame) {
    server.OnUpdate(host, frame);
  };
  callbacks.on_shutdown = [&server](RuntimeHost &host) { server.OnShutdown(host); };

  RuntimeHost host;
  if (auto run = host.Run(config, std::move(callbacks), argc, argv); !run) {
    std::fprintf(stderr, "[server] %s\n", run.error().message.c_str());
    return 1;
  }
  return host.ExitCode();
}
