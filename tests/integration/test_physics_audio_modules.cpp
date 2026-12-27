#include <doctest.h>

#if defined(MOSAIC_ENABLE_PHYSICS) && MOSAIC_ENABLE_PHYSICS
#include <mosaic/app/app.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/physics/components.hpp>
#include <mosaic/physics/module.hpp>
#include <mosaic/physics/physics_system.hpp>
#include <mosaic/physics/scene.hpp>
#include <mosaic/ecs/transforms.hpp>
#endif

#if defined(MOSAIC_ENABLE_AUDIO) && MOSAIC_ENABLE_AUDIO
#include <mosaic/audio/audio_runtime.hpp>
#include <mosaic/audio/components.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/world.hpp>
#endif

TEST_SUITE("PhysicsAndAudioModules") {

#if defined(MOSAIC_ENABLE_PHYSICS) && MOSAIC_ENABLE_PHYSICS
  TEST_CASE("Physics module activation rolls back when its systems cannot register") {
    mosaic::AppConfig cfg;
    cfg.install_crash_handler = false;
    auto app = mosaic::App::Create(cfg);
    REQUIRE(app.has_value());
    mosaic::ecs::EcsRuntime runtime;
    REQUIRE(app->Provide(&runtime).has_value());
    REQUIRE(runtime.Scheduler()
                .Register(std::make_unique<mosaic::physics::PhysicsSystem>())
                .has_value());

    CHECK_FALSE(mosaic::physics::MakePhysicsModuleDesc().activate(*app).has_value());
    CHECK(app->Query<mosaic::physics::Scene>() == nullptr);
    CHECK(runtime.Resources().TryGet<mosaic::physics::Scene>() == nullptr);
  }

  TEST_CASE("Physics Scene initializes, steps dynamic body under gravity, and "
            "shuts down cleanly") {
    mosaic::physics::Scene scene;
    CHECK_FALSE(scene.IsInitialized());

    REQUIRE(scene.Initialize(128u, 1));
    CHECK(scene.IsInitialized());

    mosaic::ecs::World world;
    const mosaic::ecs::Entity box = world.Create();

    auto &tr = mosaic::ecs::AddTransform(world, box);
    tr.position = glm::vec3(0.0f, 10.0f, 0.0f);
    tr.dirty = true;
    mosaic::world::UpdateTransforms(world, 1u);

    auto &col = world.Add<mosaic::ecs::ColliderComponent>(box);
    col.shape = mosaic::ecs::ColliderShape::Box;
    col.half_extents = glm::vec3(0.5f, 0.5f, 0.5f);

    auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(box);
    rb.motion_type = mosaic::ecs::MotionType::Dynamic;
    rb.mass = 1.0f;
    rb.gravity_factor = 1.0f;

    constexpr f32 kDt = 1.0f / 60.0f;
    for (int step = 0; step < 15; ++step) {
      scene.StepSimulation(world, kDt, 1);
    }

    CHECK(world.Get<mosaic::ecs::RigidbodyComponent>(box).body_id != ~0u);
    const glm::vec3 pos_after = world.Get<mosaic::ecs::TransformComponent>(box).position;
    CHECK(pos_after.y < 10.0f);
    CHECK(scene.LinearVelocity(world, box).y < 0.0f);

    scene.Shutdown();
    CHECK_FALSE(scene.IsInitialized());

    /* Shutdown must remain idempotent. */
    scene.Shutdown();
    CHECK_FALSE(scene.IsInitialized());
  }
#endif

#if defined(MOSAIC_ENABLE_AUDIO) && MOSAIC_ENABLE_AUDIO
  TEST_CASE("Audio Runtime handles headless init, update, and shutdown without "
            "crashing") {
    mosaic::audio::Runtime runtime;
    CHECK_FALSE(runtime.IsInitialized());

    /* Volume and mute preferences are safe to configure before Initialize(). */
    runtime.SetMasterVolume(0.75f);
    CHECK(runtime.GetMasterVolume() == doctest::Approx(0.75f));
    runtime.SetMasterMuted(true);
    CHECK(runtime.IsMasterMuted());
    runtime.SetMasterMuted(false);
    CHECK_FALSE(runtime.IsMasterMuted());

    runtime.SetBusVolume(mosaic::ecs::AudioBus::SFX, 0.5f);
    CHECK(runtime.GetBusVolume(mosaic::ecs::AudioBus::SFX) == doctest::Approx(0.5f));
    runtime.SetBusMuted(mosaic::ecs::AudioBus::Music, true);
    CHECK(runtime.IsBusMuted(mosaic::ecs::AudioBus::Music));

    /* In headless CI without audio hardware, Initialize() may return false;
     * either outcome must leave Update() and Shutdown() completely safe. */
    const bool initialized = runtime.Initialize().has_value();
    CHECK(runtime.IsInitialized() == initialized);

    mosaic::ecs::World world;
    const mosaic::ecs::Entity emitter = world.Create();
    (void)mosaic::ecs::AddTransform(world, emitter);
    (void)world.Add<mosaic::ecs::AudioSourceComponent>(emitter);

    runtime.Update(world, glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f),
                   glm::vec3(0.0f, 1.0f, 0.0f));
    runtime.SetOutputEnabled(false);
    runtime.SetOutputEnabled(true);

    runtime.Shutdown();
    CHECK_FALSE(runtime.IsInitialized());

    /* Shutdown must remain idempotent. */
    runtime.Shutdown();
    CHECK_FALSE(runtime.IsInitialized());
  }
#endif

} /* TEST_SUITE("PhysicsAndAudioModules") */
