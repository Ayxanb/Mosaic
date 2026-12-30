#include <doctest.h>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/audio/audio_settings.hpp>
#include <filesystem>

#include <array>
#include <cmath>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/ai/module.hpp>
#include <mosaic/anim_physics/module.hpp>
#include <mosaic/animation/animation_system.hpp>
#include <mosaic/animation/components.hpp>
#include <mosaic/animation/foot_placement.hpp>
#include <mosaic/animation/module.hpp>
#include <mosaic/app/app.hpp>
#include <mosaic/audio/audio_runtime.hpp>
#include <mosaic/audio/components.hpp>
#include <mosaic/audio/module.hpp>
#include <mosaic/base/reflect.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/ecs/system_context.hpp>
#include <mosaic/ecs/system_scheduler.hpp>
#include <mosaic/modules/module.hpp>
#include <mosaic/physics/components.hpp>
#include <mosaic/physics/module.hpp>
#include <mosaic/physics/scene.hpp>
#include <mosaic/serialize/type_registry.hpp>
#include <mosaic/serialize/world_serializer.hpp>

namespace {

[[nodiscard]] bool SchedulerHasSystem(const mosaic::ecs::SystemScheduler &sched,
                                      mosaic::ecs::SystemPhase phase,
                                      std::string_view expected_name) {
  const auto layers = sched.ExecutionLayers(mosaic::ecs::SystemDomain::Simulation, phase);
  for (const auto &layer : layers) {
    for (const u32 node_idx : layer) {
      if (sched.SystemNameAt(node_idx) == expected_name) {
        return true;
      }
    }
  }
  return false;
}

[[nodiscard]] mosaic::AppConfig MakeTestAppConfig() {
  mosaic::AppConfig cfg;
  cfg.worker_threads = 0u;
  cfg.serial_mode = true;
  return cfg;
}

} /* namespace */

TEST_CASE("AudioListenerComponent defaults and reflection registration") {
  static_assert(mosaic::kHasReflect<mosaic::ecs::AudioListenerComponent>,
                "AudioListenerComponent must be reflected");

  mosaic::ecs::AudioListenerComponent listener{};
  CHECK(listener.active == true);
  CHECK(listener.gain == doctest::Approx(1.0f));

  std::vector<std::string> visited_fields;
  mosaic::Reflect<mosaic::ecs::AudioListenerComponent>::ForEachField(
      listener, [&visited_fields](const char *field_name, auto &field_ref, mosaic::FieldHint) {
        visited_fields.emplace_back(field_name);
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(field_ref)>, bool>) {
          field_ref = false;
        } else if constexpr (std::is_same_v<std::remove_cvref_t<decltype(field_ref)>, f32>) {
          field_ref = 0.5f;
        }
      });

  REQUIRE(visited_fields.size() == 2u);
  CHECK(visited_fields[0] == "active");
  CHECK(visited_fields[1] == "gain");
  CHECK(listener.active == false);
  CHECK(listener.gain == doctest::Approx(0.5f));
}

TEST_CASE("AnimatorComponent root_motion_velocity and apply_to_transform") {
  mosaic::ecs::AnimatorComponent defaults{};
  CHECK(defaults.apply_to_transform == true);
  CHECK(defaults.apply_root_motion == false);
  CHECK(defaults.apply_root_rotation == false);
  CHECK(defaults.root_motion_velocity.x == doctest::Approx(0.0f));
  CHECK(defaults.root_motion_velocity.y == doctest::Approx(0.0f));
  CHECK(defaults.root_motion_velocity.z == doctest::Approx(0.0f));

  mosaic::ecs::World world;
  mosaic::ecs::CommandBuffer commands;
  mosaic::ecs::ResourceContext resources;
  mosaic::ecs::SystemScheduler scheduler;
  REQUIRE(scheduler.Register(std::make_unique<mosaic::animation::RootMotionSystem>()).has_value());
  REQUIRE(scheduler.Build().has_value());

  constexpr f32 kDt = 0.25f;
  const glm::quat rot_y_90 = glm::angleAxis(glm::half_pi<f32>(), glm::vec3(0.0f, 1.0f, 0.0f));
  const glm::vec3 local_delta(2.0f, 0.0f, 0.0f);
  const glm::vec3 expected_world_delta = rot_y_90 * local_delta;
  const glm::vec3 expected_velocity = expected_world_delta / kDt;

  SUBCASE("apply_to_transform == true updates TransformComponent and velocity") {
    const mosaic::ecs::Entity e = world.Create();
    auto &tr = mosaic::ecs::AddTransform(world, e);
    tr.position = glm::vec3(1.0f, 2.0f, 3.0f);
    tr.rotation = rot_y_90;

    auto &wt = world.Get<mosaic::ecs::WorldTransformComponent>(e);
    wt.world = glm::mat4_cast(rot_y_90);

    auto &anim = world.Add<mosaic::ecs::AnimatorComponent>(e);
    anim.apply_root_motion = true;
    anim.apply_to_transform = true;
    anim.root_motion_delta = local_delta;

    mosaic::ecs::SystemContext ctx{
        .world = &world,
        .commands = commands,
        .resources = resources,
        .dt = kDt,
        .fixed_dt = kDt,
        .fixed_alpha = 1.0f,
        .frame = 1u,
        .domain = mosaic::ecs::SystemDomain::Simulation,
        .last_run_tick = 0u,
        .current_tick = 1u,
        .deterministic = true,
    };

    REQUIRE(
        scheduler
            .Run(mosaic::ecs::SystemDomain::Simulation, mosaic::ecs::SystemPhase::PostUpdate, ctx)
            .has_value());

    const auto &tr_after = world.Get<mosaic::ecs::TransformComponent>(e);
    const auto &anim_after = world.Get<mosaic::ecs::AnimatorComponent>(e);
    const glm::vec3 expected_pos = glm::vec3(1.0f, 2.0f, 3.0f) + expected_world_delta;
    CHECK(tr_after.position.x == doctest::Approx(expected_pos.x));
    CHECK(tr_after.position.y == doctest::Approx(expected_pos.y));
    CHECK(tr_after.position.z == doctest::Approx(expected_pos.z));

    CHECK(anim_after.root_motion_velocity.x == doctest::Approx(expected_velocity.x));
    CHECK(anim_after.root_motion_velocity.y == doctest::Approx(expected_velocity.y));
    CHECK(anim_after.root_motion_velocity.z == doctest::Approx(expected_velocity.z));
  }

  SUBCASE("apply_to_transform == false preserves TransformComponent while "
          "computing velocity") {
    const mosaic::ecs::Entity e = world.Create();
    auto &tr = mosaic::ecs::AddTransform(world, e);
    tr.position = glm::vec3(10.0f, 0.0f, -5.0f);
    tr.rotation = rot_y_90;

    auto &wt = world.Get<mosaic::ecs::WorldTransformComponent>(e);
    wt.world = glm::mat4_cast(rot_y_90);

    auto &anim = world.Add<mosaic::ecs::AnimatorComponent>(e);
    anim.apply_root_motion = true;
    anim.apply_to_transform = false;
    anim.root_motion_delta = local_delta;

    mosaic::ecs::SystemContext ctx{
        .world = &world,
        .commands = commands,
        .resources = resources,
        .dt = kDt,
        .fixed_dt = kDt,
        .fixed_alpha = 1.0f,
        .frame = 1u,
        .domain = mosaic::ecs::SystemDomain::Simulation,
        .last_run_tick = 0u,
        .current_tick = 1u,
        .deterministic = true,
    };

    REQUIRE(
        scheduler
            .Run(mosaic::ecs::SystemDomain::Simulation, mosaic::ecs::SystemPhase::PostUpdate, ctx)
            .has_value());

    const auto &tr_after = world.Get<mosaic::ecs::TransformComponent>(e);
    const auto &anim_after = world.Get<mosaic::ecs::AnimatorComponent>(e);
    CHECK(tr_after.position.x == doctest::Approx(10.0f));
    CHECK(tr_after.position.y == doctest::Approx(0.0f));
    CHECK(tr_after.position.z == doctest::Approx(-5.0f));

    CHECK(anim_after.root_motion_velocity.x == doctest::Approx(expected_velocity.x));
    CHECK(anim_after.root_motion_velocity.y == doctest::Approx(expected_velocity.y));
    CHECK(anim_after.root_motion_velocity.z == doctest::Approx(expected_velocity.z));
  }

  SUBCASE("Disabled root motion zeroes velocity and leaves transform untouched") {
    const mosaic::ecs::Entity e = world.Create();
    auto &tr = mosaic::ecs::AddTransform(world, e);
    tr.position = glm::vec3(4.0f, 5.0f, 6.0f);

    auto &anim = world.Add<mosaic::ecs::AnimatorComponent>(e);
    anim.apply_root_motion = false;
    anim.apply_root_rotation = false;
    anim.root_motion_delta = local_delta;
    anim.root_motion_velocity = glm::vec3(9.0f, -3.0f, 2.0f);

    mosaic::ecs::SystemContext ctx{
        .world = &world,
        .commands = commands,
        .resources = resources,
        .dt = kDt,
        .fixed_dt = kDt,
        .fixed_alpha = 1.0f,
        .frame = 1u,
        .domain = mosaic::ecs::SystemDomain::Simulation,
        .last_run_tick = 0u,
        .current_tick = 1u,
        .deterministic = true,
    };

    REQUIRE(
        scheduler
            .Run(mosaic::ecs::SystemDomain::Simulation, mosaic::ecs::SystemPhase::PostUpdate, ctx)
            .has_value());

    const auto &tr_after = world.Get<mosaic::ecs::TransformComponent>(e);
    const auto &anim_after = world.Get<mosaic::ecs::AnimatorComponent>(e);
    CHECK(tr_after.position.x == doctest::Approx(4.0f));
    CHECK(tr_after.position.y == doctest::Approx(5.0f));
    CHECK(tr_after.position.z == doctest::Approx(6.0f));
    CHECK(anim_after.root_motion_velocity.x == doctest::Approx(0.0f));
    CHECK(anim_after.root_motion_velocity.y == doctest::Approx(0.0f));
    CHECK(anim_after.root_motion_velocity.z == doctest::Approx(0.0f));
  }

  SUBCASE("Zero dt yields zero root_motion_velocity without NaN") {
    const mosaic::ecs::Entity e = world.Create();
    auto &tr = mosaic::ecs::AddTransform(world, e);
    tr.position = glm::vec3(0.0f);

    auto &anim = world.Add<mosaic::ecs::AnimatorComponent>(e);
    anim.apply_root_motion = true;
    anim.apply_to_transform = false;
    anim.root_motion_delta = local_delta;

    mosaic::ecs::SystemContext ctx{
        .world = &world,
        .commands = commands,
        .resources = resources,
        .dt = 0.0f,
        .fixed_dt = 0.0f,
        .fixed_alpha = 1.0f,
        .frame = 1u,
        .domain = mosaic::ecs::SystemDomain::Simulation,
        .last_run_tick = 0u,
        .current_tick = 1u,
        .deterministic = true,
    };

    REQUIRE(
        scheduler
            .Run(mosaic::ecs::SystemDomain::Simulation, mosaic::ecs::SystemPhase::PostUpdate, ctx)
            .has_value());

    CHECK(std::isfinite(anim.root_motion_velocity.x));
    CHECK(std::isfinite(anim.root_motion_velocity.y));
    CHECK(std::isfinite(anim.root_motion_velocity.z));
    CHECK(anim.root_motion_velocity.x == doctest::Approx(0.0f));
    CHECK(anim.root_motion_velocity.y == doctest::Approx(0.0f));
    CHECK(anim.root_motion_velocity.z == doctest::Approx(0.0f));
  }
}

TEST_CASE("Audio module activates cleanly headless and auto-wires EcsRuntime") {
  auto app_res = mosaic::App::Create(MakeTestAppConfig());
  REQUIRE(app_res.has_value());
  mosaic::App &app = *app_res;

  mosaic::ecs::EcsRuntime ecs_rt;
  REQUIRE(app.Provide<mosaic::ecs::EcsRuntime>(&ecs_rt).has_value());
  REQUIRE(ecs_rt.AttachTo(app).has_value());

  const std::array<mosaic::ModuleDesc, 1> catalog = {
      mosaic::audio::MakeAudioModuleDesc(),
  };
  const std::array<std::string_view, 1> roots = {"mosaic.audio"};

  const auto plan = mosaic::ResolveModuleGraph(catalog, roots, mosaic::kHostApiVersion);
  REQUIRE(plan.has_value());

  mosaic::ModuleManager mgr;
  const mosaic::VoidResult act = mgr.Activate(app, *plan);
  REQUIRE(act.has_value());

  mosaic::audio::Runtime *service = app.Query<mosaic::audio::Runtime>();
  REQUIRE(service != nullptr);
  CHECK(ecs_rt.Resources().TryGet<mosaic::audio::Runtime>() == service);

  REQUIRE(ecs_rt.Rebuild().has_value());
  CHECK(SchedulerHasSystem(ecs_rt.Scheduler(), mosaic::ecs::SystemPhase::PrepareRender,
                           "mosaic.audio.update"));

  /* Exercise listener pose resolution with an active AudioListenerComponent. */
  const mosaic::ecs::Entity listener_entity = ecs_rt.GetWorld().Create();
  auto &tr = mosaic::ecs::AddTransform(ecs_rt.GetWorld(), listener_entity);
  tr.position = glm::vec3(1.0f, 2.0f, 3.0f);
  ecs_rt.GetWorld().Add<mosaic::ecs::AudioListenerComponent>(
      listener_entity, mosaic::ecs::AudioListenerComponent{.active = true, .gain = 0.25f});

  REQUIRE(app.StepFixed(1.0 / 60.0).has_value());
  CHECK(app.StepCount() == 1u);
  CHECK(service->GetListenerGain() == 0.25f);

  REQUIRE(mgr.DeactivateAll(app).has_value());
  CHECK(app.Query<mosaic::audio::Runtime>() == nullptr);
  CHECK(ecs_rt.Resources().TryGet<mosaic::audio::Runtime>() == nullptr);

  app.Unprovide<mosaic::ecs::EcsRuntime>();
  REQUIRE(app.Shutdown().has_value());
}

TEST_CASE("Audio preferences load from a non-ASCII app root") {
  /* "t\xC3\xA9st-\xD0\xB6" in UTF-8. */
  const std::filesystem::path root =
      std::filesystem::temp_directory_path() /
      mosaic::PathFromUtf8<std::filesystem::path>("mosaic_audio_t\xC3\xA9st-\xD0\xB6");
  std::filesystem::create_directories(root);
  mosaic::audio::AudioSettings saved;
  saved.master_volume = 0.25f;
  REQUIRE(mosaic::audio::SaveAudioSettings(saved, root / "audio_settings.json").has_value());

  mosaic::AppConfig cfg = MakeTestAppConfig();
  cfg.app_root = mosaic::PathArg(root).Utf8();
  auto app = mosaic::App::Create(cfg);
  REQUIRE(app.has_value());
  const mosaic::ModuleDesc module = mosaic::audio::MakeAudioModuleDesc();
  REQUIRE(module.activate(*app).has_value());
  REQUIRE(app->Query<mosaic::audio::Runtime>() != nullptr);
  CHECK(app->Query<mosaic::audio::Runtime>()->GetMasterVolume() == 0.25f);
  REQUIRE(module.deactivate(*app).has_value());

  const mosaic::ModuleDesc closed = mosaic::audio::MakeAudioModuleDesc(false);
  REQUIRE(closed.activate(*app).has_value());
  CHECK_FALSE(app->Query<mosaic::audio::Runtime>()->IsInitialized());
  CHECK(app->Query<mosaic::audio::Runtime>()->GetMasterVolume() == 0.25f);
  REQUIRE(closed.deactivate(*app).has_value());
  REQUIRE(app->Shutdown().has_value());
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
}

TEST_CASE("Physics module auto-wires service and systems on EcsRuntime") {
  auto app_res = mosaic::App::Create(MakeTestAppConfig());
  REQUIRE(app_res.has_value());
  mosaic::App &app = *app_res;

  mosaic::ecs::EcsRuntime ecs_rt;
  REQUIRE(app.Provide<mosaic::ecs::EcsRuntime>(&ecs_rt).has_value());
  REQUIRE(ecs_rt.AttachTo(app).has_value());

  const std::array<mosaic::ModuleDesc, 1> catalog = {
      mosaic::physics::MakePhysicsModuleDesc(),
  };
  const std::array<std::string_view, 1> roots = {"mosaic.physics"};

  const auto plan = mosaic::ResolveModuleGraph(catalog, roots, mosaic::kHostApiVersion);
  REQUIRE(plan.has_value());

  mosaic::ModuleManager mgr;
  REQUIRE(mgr.Activate(app, *plan).has_value());

  mosaic::physics::Scene *scene = app.Query<mosaic::physics::Scene>();
  REQUIRE(scene != nullptr);
  CHECK(scene->IsInitialized());
  CHECK(ecs_rt.Resources().TryGet<mosaic::physics::Scene>() == scene);

  REQUIRE(ecs_rt.Rebuild().has_value());
  CHECK(SchedulerHasSystem(ecs_rt.Scheduler(), mosaic::ecs::SystemPhase::Physics,
                           "mosaic.physics.step"));
  CHECK(SchedulerHasSystem(ecs_rt.Scheduler(), mosaic::ecs::SystemPhase::FrameUpdate,
                           "mosaic.physics.interpolate"));

  REQUIRE(app.StepFixed(1.0 / 60.0).has_value());
  CHECK(app.StepCount() == 1u);

  REQUIRE(mgr.DeactivateAll(app).has_value());
  CHECK(app.Query<mosaic::physics::Scene>() == nullptr);
  CHECK(ecs_rt.Resources().TryGet<mosaic::physics::Scene>() == nullptr);

  app.Unprovide<mosaic::ecs::EcsRuntime>();
  REQUIRE(app.Shutdown().has_value());
}

TEST_CASE("Animation module auto-wires systems on EcsRuntime") {
  auto app_res = mosaic::App::Create(MakeTestAppConfig());
  REQUIRE(app_res.has_value());
  mosaic::App &app = *app_res;

  mosaic::ecs::EcsRuntime ecs_rt;
  REQUIRE(app.Provide<mosaic::ecs::EcsRuntime>(&ecs_rt).has_value());
  REQUIRE(ecs_rt.AttachTo(app).has_value());

  const std::array<mosaic::ModuleDesc, 1> catalog = {
      mosaic::animation::MakeAnimationModuleDesc(),
  };
  const std::array<std::string_view, 1> roots = {"mosaic.animation"};

  const auto plan = mosaic::ResolveModuleGraph(catalog, roots, mosaic::kHostApiVersion);
  REQUIRE(plan.has_value());

  mosaic::ModuleManager mgr;
  REQUIRE(mgr.Activate(app, *plan).has_value());

  REQUIRE(ecs_rt.Rebuild().has_value());
  CHECK(SchedulerHasSystem(ecs_rt.Scheduler(), mosaic::ecs::SystemPhase::PreUpdate,
                           "mosaic.animation.locomotion"));
  CHECK(SchedulerHasSystem(ecs_rt.Scheduler(), mosaic::ecs::SystemPhase::Update,
                           "mosaic.animation.animator"));
  CHECK(SchedulerHasSystem(ecs_rt.Scheduler(), mosaic::ecs::SystemPhase::PostUpdate,
                           "mosaic.animation.root_motion"));

  REQUIRE(app.StepFixed(1.0 / 60.0).has_value());
  CHECK(app.StepCount() == 1u);

  REQUIRE(mgr.DeactivateAll(app).has_value());
  app.Unprovide<mosaic::ecs::EcsRuntime>();
  REQUIRE(app.Shutdown().has_value());
}

TEST_CASE("Animation physics module gives feet the ground of the scene and wires ragdolls") {
  auto app_res = mosaic::App::Create(MakeTestAppConfig());
  REQUIRE(app_res.has_value());
  mosaic::App &app = *app_res;

  mosaic::ecs::EcsRuntime ecs_rt;
  REQUIRE(app.Provide(&ecs_rt).has_value());
  REQUIRE(ecs_rt.AttachTo(app).has_value());

  const std::array<mosaic::ModuleDesc, 3> catalog = {
      mosaic::anim_physics::MakeAnimPhysicsModuleDesc(),
      mosaic::animation::MakeAnimationModuleDesc(),
      mosaic::physics::MakePhysicsModuleDesc(),
  };
  const std::array<std::string_view, 1> roots = {"mosaic.anim_physics"};
  const auto plan = mosaic::ResolveModuleGraph(catalog, roots, mosaic::kHostApiVersion);
  REQUIRE(plan.has_value());

  mosaic::ModuleManager mgr;
  REQUIRE(mgr.Activate(app, *plan).has_value());
  CHECK(mgr.ActiveModules().size() == 3u);

  const auto *query = ecs_rt.Resources().TryGet<const mosaic::animation::GroundQuery>();
  REQUIRE(query != nullptr);
  CHECK(query->cast != nullptr);
  CHECK(query->context == app.Query<mosaic::physics::Scene>());

  REQUIRE(ecs_rt.Rebuild().has_value());
  CHECK(SchedulerHasSystem(ecs_rt.Scheduler(), mosaic::ecs::SystemPhase::PostUpdate,
                           "mosaic.anim_physics.ragdoll"));
  REQUIRE(app.StepFixed(1.0 / 60.0).has_value());

  REQUIRE(mgr.DeactivateAll(app).has_value());
  CHECK(app.Query<mosaic::animation::GroundQuery>() == nullptr);
  app.Unprovide<mosaic::ecs::EcsRuntime>();
  REQUIRE(app.Shutdown().has_value());
}

TEST_CASE("Animation physics module leaves the ground query of the game in place") {
  auto app_res = mosaic::App::Create(MakeTestAppConfig());
  REQUIRE(app_res.has_value());
  mosaic::App &app = *app_res;
  const auto own = app.EmplaceResource<mosaic::animation::GroundQuery>();
  REQUIRE(own.has_value());

  mosaic::ModuleManager mgr;
  const std::array<mosaic::ModuleDesc, 3> modules = {
      mosaic::physics::MakePhysicsModuleDesc(),
      mosaic::animation::MakeAnimationModuleDesc(),
      mosaic::anim_physics::MakeAnimPhysicsModuleDesc(),
  };
  REQUIRE(mgr.ActivateModules(app, modules).has_value());
  CHECK(app.Query<mosaic::animation::GroundQuery>() == *own);
  CHECK((*own)->cast == nullptr);

  REQUIRE(mgr.DeactivateAll(app).has_value());
  CHECK(app.Query<mosaic::animation::GroundQuery>() == *own);
  REQUIRE(app.Shutdown().has_value());
}

TEST_CASE("AI module auto-wires systems on EcsRuntime") {
  auto app_res = mosaic::App::Create(MakeTestAppConfig());
  REQUIRE(app_res.has_value());
  mosaic::App &app = *app_res;

  mosaic::ecs::EcsRuntime ecs_rt;
  REQUIRE(app.Provide<mosaic::ecs::EcsRuntime>(&ecs_rt).has_value());
  REQUIRE(ecs_rt.AttachTo(app).has_value());

  const std::array<mosaic::ModuleDesc, 1> catalog = {
      mosaic::ai::MakeAiModuleDesc(),
  };
  const std::array<std::string_view, 1> roots = {"mosaic.ai"};

  const auto plan = mosaic::ResolveModuleGraph(catalog, roots, mosaic::kHostApiVersion);
  REQUIRE(plan.has_value());

  mosaic::ModuleManager mgr;
  REQUIRE(mgr.Activate(app, *plan).has_value());

  REQUIRE(ecs_rt.Rebuild().has_value());
  CHECK(SchedulerHasSystem(ecs_rt.Scheduler(), mosaic::ecs::SystemPhase::Update,
                           "mosaic.ai.navigation"));
  CHECK(SchedulerHasSystem(ecs_rt.Scheduler(), mosaic::ecs::SystemPhase::Update,
                           "mosaic.ai.behavior_tree"));

  constexpr f64 kDt = 0.05;
  REQUIRE(app.StepFixed(kDt).has_value());
  CHECK(app.StepCount() == 1u);

  REQUIRE(mgr.DeactivateAll(app).has_value());

  app.Unprovide<mosaic::ecs::EcsRuntime>();
  REQUIRE(app.Shutdown().has_value());
}

TEST_CASE("All subsystem modules auto-wire together and tick cleanly") {
  auto app_res = mosaic::App::Create(MakeTestAppConfig());
  REQUIRE(app_res.has_value());
  mosaic::App &app = *app_res;

  mosaic::ecs::EcsRuntime ecs_rt;
  REQUIRE(app.Provide<mosaic::ecs::EcsRuntime>(&ecs_rt).has_value());
  REQUIRE(ecs_rt.AttachTo(app).has_value());

  const std::array<mosaic::ModuleDesc, 5> catalog = {
      mosaic::physics::MakePhysicsModuleDesc(),
      mosaic::audio::MakeAudioModuleDesc(),
      mosaic::animation::MakeAnimationModuleDesc(),
      mosaic::anim_physics::MakeAnimPhysicsModuleDesc(),
      mosaic::ai::MakeAiModuleDesc(),
  };
  const std::array<std::string_view, 5> roots = {
      "mosaic.physics", "mosaic.audio", "mosaic.animation", "mosaic.anim_physics", "mosaic.ai",
  };

  const auto plan = mosaic::ResolveModuleGraph(catalog, roots, mosaic::kHostApiVersion);
  REQUIRE(plan.has_value());

  mosaic::ModuleManager mgr;
  REQUIRE(mgr.Activate(app, *plan).has_value());
  CHECK(mgr.ActiveModules().size() == 5u);

  CHECK(ecs_rt.Resources().TryGet<mosaic::physics::Scene>() == app.Query<mosaic::physics::Scene>());
  CHECK(ecs_rt.Resources().TryGet<mosaic::audio::Runtime>() == app.Query<mosaic::audio::Runtime>());

  REQUIRE(ecs_rt.Rebuild().has_value());

  const u32 start_tick = ecs_rt.GetWorld().CurrentTick();
  for (u32 step = 0u; step < 3u; ++step) {
    REQUIRE(app.StepFixed(1.0 / 60.0).has_value());
  }
  CHECK(app.StepCount() == 3u);
  CHECK(ecs_rt.GetWorld().CurrentTick() >= start_tick + 3u);

  REQUIRE(mgr.DeactivateAll(app).has_value());
  CHECK(app.Query<mosaic::physics::Scene>() == nullptr);
  CHECK(app.Query<mosaic::audio::Runtime>() == nullptr);
  CHECK(ecs_rt.Resources().TryGet<mosaic::physics::Scene>() == nullptr);
  CHECK(ecs_rt.Resources().TryGet<mosaic::audio::Runtime>() == nullptr);

  app.Unprovide<mosaic::ecs::EcsRuntime>();
  REQUIRE(app.Shutdown().has_value());
}

TEST_CASE("Deactivated modules leave no systems behind and can activate again") {
  auto app_res = mosaic::App::Create(MakeTestAppConfig());
  REQUIRE(app_res.has_value());
  mosaic::App &app = *app_res;

  mosaic::ecs::EcsRuntime ecs_rt;
  REQUIRE(app.Provide(&ecs_rt).has_value());
  REQUIRE(ecs_rt.AttachTo(app).has_value());

  const std::array<mosaic::ModuleDesc, 5> catalog = {
      mosaic::physics::MakePhysicsModuleDesc(),
      mosaic::audio::MakeAudioModuleDesc(),
      mosaic::animation::MakeAnimationModuleDesc(),
      mosaic::anim_physics::MakeAnimPhysicsModuleDesc(),
      mosaic::ai::MakeAiModuleDesc(),
  };
  mosaic::ModuleManager mgr;
  for (int round = 0; round < 2; ++round) {
    REQUIRE(mgr.ActivateModules(app, catalog).has_value());
    REQUIRE(app.StepFixed(1.0 / 60.0).has_value());
    CHECK(SchedulerHasSystem(ecs_rt.Scheduler(), mosaic::ecs::SystemPhase::Update,
                             "mosaic.ai.perception"));

    REQUIRE(mgr.DeactivateAll(app).has_value());
    REQUIRE(app.StepFixed(1.0 / 60.0).has_value());
    for (const auto phase :
         {mosaic::ecs::SystemPhase::PreUpdate, mosaic::ecs::SystemPhase::Physics,
          mosaic::ecs::SystemPhase::Update, mosaic::ecs::SystemPhase::PostUpdate,
          mosaic::ecs::SystemPhase::FrameUpdate, mosaic::ecs::SystemPhase::PrepareRender}) {
      CHECK(
          ecs_rt.Scheduler().ExecutionLayers(mosaic::ecs::SystemDomain::Simulation, phase).empty());
    }
  }
  REQUIRE(app.Shutdown().has_value());
}

TEST_CASE("Modules register their components on activation and remove them on deactivation") {
  auto app_res = mosaic::App::Create(MakeTestAppConfig());
  REQUIRE(app_res.has_value());
  mosaic::App &app = *app_res;
  mosaic::serialize::TypeRegistry types;
  REQUIRE(app.Provide(&types).has_value());
  const std::size_t core_types = types.Types().size();

  mosaic::ModuleManager manager;
  const std::array<mosaic::ModuleDesc, 4> modules = {
      mosaic::physics::MakePhysicsModuleDesc(),
      mosaic::animation::MakeAnimationModuleDesc(),
      mosaic::anim_physics::MakeAnimPhysicsModuleDesc(),
      mosaic::ai::MakeAiModuleDesc(),
  };
  REQUIRE(manager.ActivateModules(app, modules).has_value());
  CHECK(types.Find("collider") != nullptr);
  CHECK(types.Find("animator") != nullptr);
  CHECK(types.Find("ragdoll") != nullptr);
  CHECK(types.Find("perception") != nullptr);

  REQUIRE(manager.DeactivateAll(app).has_value());
  CHECK(types.Types().size() == core_types);
}

namespace {

/* The physics components' angle fields as schema 1 saved them. */
struct DegreesCollider {
  glm::vec3 rotation_euler_deg{0.0f};
};
struct DegreesCharacter {
  f32 max_slope_deg = 0.0f;
};

} /* namespace */

MOSAIC_REFLECT_BEGIN(DegreesCollider)
MOSAIC_REFLECT_FIELD(rotation_euler_deg)
MOSAIC_REFLECT_END()
MOSAIC_REFLECT_BEGIN(DegreesCharacter)
MOSAIC_REFLECT_FIELD(max_slope_deg)
MOSAIC_REFLECT_END()

TEST_CASE("Physics schema 1 degree fields load as radians from scenes and binary state") {
  auto app_res = mosaic::App::Create(MakeTestAppConfig());
  REQUIRE(app_res.has_value());
  mosaic::App &app = *app_res;
  mosaic::serialize::TypeRegistry types;
  REQUIRE(app.Provide(&types).has_value());
  mosaic::ModuleManager manager;
  const std::array<mosaic::ModuleDesc, 1> modules = {mosaic::physics::MakePhysicsModuleDesc()};
  REQUIRE(manager.ActivateModules(app, modules).has_value());

  mosaic::ecs::World world;
  const mosaic::ecs::Entity scene_entity = world.Create();
  const auto collider = mosaic::JsonValue::Parse(R"({"rotation_euler_deg": [0, 90, 0]})");
  REQUIRE(collider.has_value());
  const auto migrated = types.ReadComponent(world, scene_entity, "collider", collider->View());
  REQUIRE(migrated.has_value());
  CHECK(*migrated == 1u);
  CHECK(world.Get<mosaic::ecs::ColliderComponent>(scene_entity).rotation_euler.y ==
        doctest::Approx(glm::radians(90.0f)));

  mosaic::serialize::TypeRegistry old_types;
  REQUIRE(old_types.Register<DegreesCollider>("collider", "Collider", "Physics").has_value());
  REQUIRE(old_types.Register<DegreesCharacter>("character_controller", "Character", "Physics")
              .has_value());
  mosaic::ecs::World old_world;
  const mosaic::ecs::Entity saved = old_world.Create();
  old_world.Add<DegreesCollider>(saved).rotation_euler_deg = {45.0f, 0.0f, 0.0f};
  old_world.Add<DegreesCharacter>(saved).max_slope_deg = 30.0f;
  std::vector<u8> blob;
  mosaic::serialize::SaveWorldToBlob(old_world, old_types, blob);

  mosaic::ecs::World loaded;
  const auto summary = mosaic::serialize::LoadWorldFromBlob(loaded, types, blob);
  REQUIRE(summary.has_value());
  CHECK(summary->migrations_applied == 2u);
  u32 found = 0u;
  for (auto [e, col, character] :
       loaded.View<mosaic::ecs::ColliderComponent, mosaic::ecs::CharacterControllerComponent>()) {
    CHECK(col.rotation_euler.x == doctest::Approx(glm::radians(45.0f)));
    CHECK(character.max_slope == doctest::Approx(glm::radians(30.0f)));
    ++found;
  }
  CHECK(found == 1u);

  REQUIRE(manager.DeactivateAll(app).has_value());
  REQUIRE(app.Shutdown().has_value());
}
