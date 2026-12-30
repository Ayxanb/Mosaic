#include "fps_state.hpp"

namespace fps_sample {

/* Keys, mouse and gamepad for the same actions. The player's file wins over these defaults; the
   first run writes it, so there is something to edit. */
void FpsSampleState::SetupActions(std::string_view app_name) {
  using mosaic::input::GamepadButton;
  gameplay_context = actions->RegisterContext("gameplay");
  jump_action_id = actions->RegisterAction("jump", gameplay_context);
  fire_action_id = actions->RegisterAction("fire", gameplay_context);
  throw_action_id = actions->RegisterAction("throw", gameplay_context);
  actions->BindKey(jump_action_id, mosaic::input::Keys::Space);
  actions->BindGamepadButton(jump_action_id, GamepadButton::A);
  actions->BindButton(fire_action_id, mosaic::input::Buttons::Left);
  actions->BindGamepadButton(fire_action_id, GamepadButton::RightShoulder);
  actions->BindButton(throw_action_id, mosaic::input::Buttons::Right);
  actions->BindGamepadButton(throw_action_id, GamepadButton::LeftShoulder);

  const std::string file = mosaic::platform::fs::UserDataDir(app_name) + "/bindings.json";
  auto loaded = actions->LoadBindings(file);
  if (!loaded && loaded.error().category == mosaic::ErrorCategory::FileNotFound) {
    loaded = actions->SaveBindings(file);
  }
  if (!loaded) {
    std::fprintf(stderr, "[FPS] %s: %s\n", file.c_str(), loaded.error().message.c_str());
  }
}

/* Locks the cursor and turns the gameplay actions on, or the reverse. */
void FpsSampleState::SetPlaying(bool playing) {
  mosaic::input::SetCursorLocked(playing);
  actions->ResetContextStack();
  if (playing) {
    actions->PushContext(gameplay_context);
  }
}

/* Pushes everything loose around the projectile away from it. */
void FpsSampleState::Detonate(mosaic::ecs::Entity projectile) {
  auto &world = ecs_runtime.GetWorld();
  const glm::vec3 center = world.Get<mosaic::ecs::TransformComponent>(projectile).position;
  std::array<mosaic::ecs::Entity, 64> touched{};
  const u32 count =
      physics_scene->OverlapSphere(center, kBlastRadius, touched, {.ignore_entity = projectile});
  for (const mosaic::ecs::Entity e : std::span(touched).first(count)) {
    const auto *body = world.TryGet<mosaic::ecs::RigidbodyComponent>(e);
    if (body == nullptr || body->motion_type != mosaic::ecs::MotionType::Dynamic) {
      continue;
    }
    const glm::vec3 away = world.Get<mosaic::ecs::TransformComponent>(e).position - center;
    const f32 distance = glm::length(away);
    const f32 falloff = std::max(0.2f, 1.0f - distance / kBlastRadius);
    const glm::vec3 direction = distance > 1e-3f ? away / distance : glm::vec3(0.0f, 1.0f, 0.0f);
    physics_scene->AddImpulse(world, e,
                              (direction + glm::vec3(0.0f, 0.5f, 0.0f)) * kBlastImpulse * falloff);
    if (auto *vis = world.TryGet<RenderVisual>(e)) {
      vis->hit_flash = 1.0f;
    }
  }
  if (audio_runtime->IsInitialized()) {
    audio_runtime->PlayOneShot3D({.asset_path = "audio/hit.wav",
                                  .position = center,
                                  .bus = mosaic::ecs::AudioBus::SFX,
                                  .pitch = 0.5f});
  }
  const f32 shake = 1.0f - glm::distance(center, cam_pos) / 10.0f;
  if (shake > 0.0f) {
    (void)mosaic::input::GamepadRumble(mosaic::input::PrimaryGamepad(), shake, 0.5f * shake, 220u);
  }
}

/* Where a shot down drone comes back: its first patrol point that nothing stands in. */
glm::vec3 FpsSampleState::FreeSpawnPoint(const SentinelBotComponent &bot,
                                         mosaic::ecs::Entity self) const {
  std::array<mosaic::ecs::Entity, 1> blocker{};
  for (const glm::vec3 &point : bot.waypoints) {
    if (physics_scene->OverlapBox(point, glm::vec3(0.5f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                                  blocker, {.ignore_entity = self}) == 0u) {
      return point;
    }
  }
  return bot.spawn_pos;
}

void FpsSampleState::OnFixedUpdate(mosaic::RuntimeHost &host, f64 fixed_dt) {
  EnsureProfilerFrameStarted();
  PROFILE_SCOPE("FpsSample::OnFixedUpdate");

  auto &world = ecs_runtime.GetWorld();
  const f32 step_dt = static_cast<f32>(fixed_dt);

  /* The host has already run this step's modules: AI, physics, and transforms
     of kinematic sentinels. React to the results here. */
  alerted_sentinel_count = 0u;
  for (auto [e, bot, vis] : world.View<const SentinelBotComponent, RenderVisual>()) {
    (void)e;
    alerted_sentinel_count += bot.alerted ? 1u : 0u;
    const glm::vec3 color = bot.alerted ? config.alert_color : config.patrol_color;
    vis.color = {color, 0.16f};
    vis.emissive_color = color;
    vis.emissive_strength = bot.alerted ? 3.6f : 2.4f;
  }

  for (auto [e, proj] : world.View<ProjectileComponent>()) {
    if (!proj.launched) {
      physics_scene->SetLinearVelocity(world, e, proj.pending_velocity);
      proj.launched = true;
    }
    proj.age += step_dt;
  }
  std::erase_if(projectiles, [&](mosaic::ecs::Entity e) {
    if (world.IsValid(e) && world.Get<ProjectileComponent>(e).age < kProjectileFuseSec) {
      return false;
    }
    if (world.IsValid(e)) {
      Detonate(e);
      world.Destroy(e);
    }
    return true;
  });

  /* Poll sensor trigger events for the arena boost pad */
  for (const mosaic::physics::TriggerEvent &ev : physics_scene->TriggerEvents()) {
    if (ev.trigger_entity != boost_pad_entity) {
      continue;
    }
    if (ev.phase == mosaic::physics::TriggerPhase::Enter) {
      ++trigger_count;
      boost_zone_timer = 1.25f;
      if (ev.other_entity == player_entity && world.IsValid(player_entity) &&
          world.Has<mosaic::ecs::CharacterControllerComponent>(player_entity)) {
        auto &cc = world.Get<mosaic::ecs::CharacterControllerComponent>(player_entity);
        cc.velocity.y = kBoostPadJumpSpeed;
        (void)mosaic::input::GamepadRumble(mosaic::input::PrimaryGamepad(), 0.6f, 0.2f, 180u);
        player_in_boost_zone = true;
      } else if (world.IsValid(ev.other_entity) &&
                 world.Has<mosaic::ecs::RigidbodyComponent>(ev.other_entity)) {
        const auto &rb = world.Get<mosaic::ecs::RigidbodyComponent>(ev.other_entity);
        if (rb.motion_type == mosaic::ecs::MotionType::Dynamic) {
          physics_scene->AddImpulse(world, ev.other_entity,
                                    glm::vec3(0.0f, kBoostPadImpulseY, 0.0f));
        }
      }
      if (world.IsValid(boost_pad_visual_entity) &&
          world.Has<RenderVisual>(boost_pad_visual_entity)) {
        world.Get<RenderVisual>(boost_pad_visual_entity).hit_flash = 1.0f;
      }
      if (audio_runtime->IsInitialized()) {
        audio_runtime->PlayOneShot3D(mosaic::audio::OneShot3DDesc{
            .asset_path = "audio/step.wav",
            .position = kBoostPadPos,
            .bus = mosaic::ecs::AudioBus::SFX,
            .gain = 0.85f,
            .pitch = 0.6f,
        });
      }
    } else if (ev.phase == mosaic::physics::TriggerPhase::Stay) {
      if (ev.other_entity == player_entity) {
        player_in_boost_zone = true;
      }
    } else if (ev.phase == mosaic::physics::TriggerPhase::Exit) {
      if (ev.other_entity == player_entity) {
        player_in_boost_zone = false;
      }
    }
  }

  mosaic::world::UpdateTransforms(world, host.FrameState().fixed_step_count, false);
}

void FpsSampleState::OnUpdate(mosaic::RuntimeHost &host, const mosaic::RuntimeFrameState &frame) {
  EnsureProfilerFrameStarted();
  PROFILE_SCOPE("FpsSample::OnUpdate");

  frame_time_history.PushFrameMs(static_cast<f32>(frame.frame_dt * 1000.0));
  const f32 dt = std::min(static_cast<f32>(frame.frame_dt), 0.05f);
  auto &world = ecs_runtime.GetWorld();

  /* Escape unlocks cursor first; pressing Escape while unlocked exits */
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::Escape)) {
    if (mosaic::input::IsCursorLocked()) {
      SetPlaying(false);
    } else {
      host.RequestExit(0);
      FinishProfilerFrame();
      return;
    }
  }

  /* Live feature toggles */
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::F1)) {
    debug_draw_enabled = !debug_draw_enabled;
  }
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::F2)) {
    bloom_enabled = !bloom_enabled;
  }
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::F3)) {
    clustered_lights_enabled = !clustered_lights_enabled;
  }
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::F4)) {
    ssao_enabled = !ssao_enabled;
  }
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::F5)) {
    gpu_culling_enabled = !gpu_culling_enabled;
  }
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::F6)) {
    shadows_enabled = !shadows_enabled;
  }
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::F7)) {
    world_fx_enabled = !world_fx_enabled;
  }
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::F8) && tessellation_supported) {
    tessellation_enabled = !tessellation_enabled;
  }
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::F9)) {
    aa_mode = CycleAaMode(aa_mode);
    if (aa_mode == mosaic::gfx_3d::AntiAliasingMode::Taa) {
      reset_taa_next_frame = true;
    }
  }
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::F10)) {
    sharpen_strength = CycleSharpenStrength(sharpen_strength);
  }
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::M)) {
    parallax_enabled = !parallax_enabled;
  }

  /* Reset arena (R) */
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::R)) {
    physics_scene->ResetWorld(world);
    listener_entity = mosaic::ecs::InvalidEntity;
    world = mosaic::ecs::World{};
    projectiles.clear();
    tracers.clear();
    score = 0u;
    trigger_count = 0u;
    last_ray_hits = 0u;
    boost_zone_timer = 0.0f;
    player_in_boost_zone = false;
    hitmarker_timer = 0.0f;
    alerted_sentinel_count = 0u;
    player_noise_timer = 0.0f;
    const ArenaHandles handles = SpawnArenaAndPlayer(world, type_registry, prefab_registry,
                                                     config.sentinel_routes, sentinel_tree);
    player_entity = handles.player;
    beacon_entity = handles.beacon;
    boost_pad_entity = handles.boost_pad;
    boost_pad_visual_entity = handles.boost_pad_visual;
    prefab_instance_count = handles.prefab_instances;
    cam_yaw = 0.0f;
    cam_pitch = -0.06f;
    mosaic::world::UpdateTransforms(world, frame.frame_index, true);
  }

  const bool cursor_locked = mosaic::input::IsCursorLocked();
  if (!cursor_locked && mosaic::input::IsButtonPressed(mosaic::input::Buttons::Left)) {
    SetPlaying(true);
  }

  /* Mouse look when cursor is locked */
  if (cursor_locked) {
    f32 mdx = 0.0f;
    f32 mdy = 0.0f;
    mosaic::input::GetMouseDeltaF(&mdx, &mdy);
    cam_yaw -= mdx * kMouseSensitivity;
    cam_pitch =
        std::clamp(cam_pitch - mdy * kMouseSensitivity, glm::radians(-85.0f), glm::radians(85.0f));
  }

  const glm::vec3 flat_fwd{-std::sin(cam_yaw), 0.0f, -std::cos(cam_yaw)};
  const glm::vec3 flat_right{std::cos(cam_yaw), 0.0f, -std::sin(cam_yaw)};
  cam_fwd = glm::normalize(glm::vec3{
      -std::sin(cam_yaw) * std::cos(cam_pitch),
      std::sin(cam_pitch),
      -std::cos(cam_yaw) * std::cos(cam_pitch),
  });
  cam_right = glm::normalize(glm::cross(cam_fwd, glm::vec3(0.0f, 1.0f, 0.0f)));
  cam_up = glm::normalize(glm::cross(cam_right, cam_fwd));

  /* Drive Jolt CharacterControllerComponent with WASD + Shift + Space + C */
  glm::vec3 move_dir{0.0f};
  if (mosaic::input::IsKeyDown(mosaic::input::Keys::W)) {
    move_dir += flat_fwd;
  }
  if (mosaic::input::IsKeyDown(mosaic::input::Keys::S)) {
    move_dir -= flat_fwd;
  }
  if (mosaic::input::IsKeyDown(mosaic::input::Keys::D)) {
    move_dir += flat_right;
  }
  if (mosaic::input::IsKeyDown(mosaic::input::Keys::A)) {
    move_dir -= flat_right;
  }
  const bool crouching = mosaic::input::IsKeyDown(mosaic::input::Keys::C) ||
                         mosaic::input::IsKeyDown(mosaic::input::Keys::LControl) ||
                         mosaic::input::IsKeyDown(mosaic::input::Keys::Control);
  const bool sprinting = !crouching && (mosaic::input::IsKeyDown(mosaic::input::Keys::LShift) ||
                                        mosaic::input::IsKeyDown(mosaic::input::Keys::RShift) ||
                                        mosaic::input::IsKeyDown(mosaic::input::Keys::Shift));
  const f32 speed = crouching ? (config.walk_speed * 0.55f)
                              : (sprinting ? config.sprint_speed : config.walk_speed);

  glm::vec3 player_pos = kPlayerSpawnPos;
  is_moving = false;
  if (world.IsValid(player_entity) &&
      world.Has<mosaic::ecs::CharacterControllerComponent>(player_entity) &&
      world.Has<mosaic::ecs::TransformComponent>(player_entity)) {
    auto &cc = world.Get<mosaic::ecs::CharacterControllerComponent>(player_entity);
    const auto &tr = world.Get<mosaic::ecs::TransformComponent>(player_entity);
    player_pos = tr.position;
    cc.want_crouch = crouching;

    if (!was_grounded && cc.grounded) {
      landing_kick = 0.10f;
    }
    was_grounded = cc.grounded;

    if (glm::dot(move_dir, move_dir) > 1e-4f) {
      const glm::vec3 wish = glm::normalize(move_dir) * speed;
      cc.velocity.x = wish.x;
      cc.velocity.z = wish.z;
      is_moving = true;
    } else {
      cc.velocity.x *= std::max(0.0f, 1.0f - 12.0f * dt);
      cc.velocity.z *= std::max(0.0f, 1.0f - 12.0f * dt);
    }

    if ((cc.grounded || cc.coyote_timer > 0.0f) &&
        actions->ConsumeBufferedAction(jump_action_id, kJumpBufferSeconds)) {
      cc.velocity.y = config.jump_speed;
    }
  }

  const f32 target_eye = crouching ? 0.22f : kPlayerEyeOffset;
  eye_height += (target_eye - eye_height) * std::min(1.0f, dt * 12.0f);
  landing_kick = std::max(0.0f, landing_kick - dt * 0.75f);

  if (is_moving) {
    bob_phase += dt * (sprinting ? 13.5f : (crouching ? 6.5f : 9.5f));
  }
  /* One footstep per half bob cycle while on the ground. */
  const u32 steps = static_cast<u32>(bob_phase / glm::pi<f32>());
  if (steps != footstep_count) {
    footstep_count = steps;
    if (was_grounded && !crouching && audio_runtime->IsInitialized()) {
      audio_runtime->PlayOneShot2D("audio/step.wav", 0.35f, mosaic::ecs::AudioBus::SFX);
    }
  }
  recoil = std::max(0.0f, recoil - dt * 5.5f);
  muzzle_flash = std::max(0.0f, muzzle_flash - dt * 14.0f);
  hitmarker_timer = std::max(0.0f, hitmarker_timer - dt * 4.5f);
  boost_zone_timer = std::max(0.0f, boost_zone_timer - dt);
  player_noise_timer = std::max(0.0f, player_noise_timer - dt);
  trace_export_timer = std::max(0.0f, trace_export_timer - dt);

  cam_pos = player_pos + glm::vec3(0.0f, eye_height - landing_kick, 0.0f);
  muzzle_pos = cam_pos + cam_right * 0.26f - cam_up * 0.16f + cam_fwd * 0.65f;

  /* Animate hovering emissive beacon core */
  if (world.IsValid(beacon_entity) && world.Has<mosaic::ecs::TransformComponent>(beacon_entity)) {
    const f32 t = static_cast<f32>(frame.elapsed_seconds);
    auto &btr = world.Get<mosaic::ecs::TransformComponent>(beacon_entity);
    btr.position.y = 2.25f + std::sin(t * 2.2f) * 0.22f;
    btr.rotation = glm::angleAxis(t * 0.85f, glm::vec3(0.0f, 1.0f, 0.0f));
    btr.dirty = true;
  }

  /* Fire: Multi-hit RayCastAll + AddImpulse + visible tracer */
  if (actions->ActionPressed(fire_action_id)) {
    recoil = 1.0f;
    (void)mosaic::input::GamepadRumbleTriggers(mosaic::input::PrimaryGamepad(), 0.0f, 0.7f, 60u);
    muzzle_flash = 1.0f;
    player_noise_timer = 0.45f;
    if (audio_runtime->IsInitialized()) {
      audio_runtime->PlayOneShot2D("audio/shot.wav", 0.6f, mosaic::ecs::AudioBus::SFX);
    }
    const u32 score_before = score;
    std::array<mosaic::physics::RayHit, 16> hits{};
    const u32 hit_count = physics_scene->RayCastAll(cam_pos, cam_fwd, 120.0f, hits);
    last_ray_hits = hit_count;
    if (hit_count > 0u) {
      const mosaic::physics::RayHit &hit = hits[0];
      tracers.push_back(TracerRecord{
          .start = muzzle_pos,
          .end = hit.point,
          .hit_normal = hit.normal,
          .has_hit = true,
          .remaining = 0.55f,
      });
      bool scored = false;
      if (world.IsValid(hit.entity) && world.Has<mosaic::ecs::RigidbodyComponent>(hit.entity)) {
        const auto &rb = world.Get<mosaic::ecs::RigidbodyComponent>(hit.entity);
        if (rb.motion_type == mosaic::ecs::MotionType::Dynamic) {
          physics_scene->AddImpulse(world, hit.entity,
                                    cam_fwd * 24.0f + glm::vec3(0.0f, 4.0f, 0.0f));
          hitmarker_timer = 1.0f;
          score += 100u;
          scored = true;
        }
      }
      if (world.IsValid(hit.entity) && world.Has<SentinelBotComponent>(hit.entity)) {
        auto &bot = world.Get<SentinelBotComponent>(hit.entity);
        if (world.Has<mosaic::ecs::TransformComponent>(hit.entity)) {
          auto &btr = world.Get<mosaic::ecs::TransformComponent>(hit.entity);
          glm::vec3 away = btr.position - player_pos;
          away.y = 0.0f;
          const f32 away_len = glm::length(away);
          bot.scatter_dir = (away_len > 1e-4f) ? (away / away_len) : glm::vec3(1.0f, 0.0f, 0.0f);
          btr.position = FreeSpawnPoint(bot, hit.entity);
          btr.dirty = true;
        }
        bot.scatter_timer = 1.0f;
        bot.ground_y = 0.0f; /* every spawn is on the floor */
        bot.alerted = false;
        if (world.Has<mosaic::ai::PerceptionComponent>(hit.entity)) {
          auto &perc = world.Get<mosaic::ai::PerceptionComponent>(hit.entity);
          perc.detected_target = mosaic::ecs::InvalidEntity;
          perc.time_since_seen = 1e6f;
          perc.has_line_of_sight = false;
        }
        hitmarker_timer = 1.0f;
        score += 150u;
        scored = true;
      }
      if (world.IsValid(hit.entity) && world.Has<RenderVisual>(hit.entity)) {
        auto &vis = world.Get<RenderVisual>(hit.entity);
        vis.hit_flash = 1.0f;
        if (!scored && vis.is_target) {
          hitmarker_timer = 1.0f;
          score += 100u;
        }
      }
      for (u32 i = 1u; i < hit_count; ++i) {
        const auto sec = hits[i].entity;
        if (world.IsValid(sec) && world.Has<RenderVisual>(sec)) {
          auto &vis = world.Get<RenderVisual>(sec);
          if (vis.is_crate || vis.is_target) {
            vis.hit_flash = std::max(vis.hit_flash, 0.45f);
          }
        }
      }
    } else {
      tracers.push_back(TracerRecord{
          .start = muzzle_pos,
          .end = cam_pos + cam_fwd * 80.0f,
          .hit_normal = {0.0f, 1.0f, 0.0f},
          .has_hit = false,
          .remaining = 0.45f,
      });
    }
    if (score != score_before && audio_runtime->IsInitialized()) {
      audio_runtime->PlayOneShot2D("audio/hit.wav", 0.7f, mosaic::ecs::AudioBus::SFX);
    }
  }

  /* Throw: Spawn dynamic Jolt sphere projectile, which goes off after its fuse */
  if (actions->ActionPressed(throw_action_id)) {
    recoil = 1.0f;
    player_noise_timer = 0.45f;
    if (projectiles.size() >= kMaxProjectiles) {
      const auto oldest = projectiles.front();
      projectiles.erase(projectiles.begin());
      if (world.IsValid(oldest)) {
        world.Destroy(oldest);
      }
    }
    const auto proj_e = world.Create();
    auto &tr = mosaic::ecs::AddTransform(world, proj_e);
    tr.position = muzzle_pos + cam_fwd * 0.25f;
    tr.scale = {0.42f, 0.42f, 0.42f};
    tr.dirty = true;

    auto &col = world.Add<mosaic::ecs::ColliderComponent>(proj_e);
    col.shape = mosaic::ecs::ColliderShape::Sphere;
    col.radius = 0.5f;
    col.restitution = 0.45f;
    col.friction = 0.35f;

    auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(proj_e);
    rb.motion_type = mosaic::ecs::MotionType::Dynamic;
    rb.mass = 2.8f;
    rb.ccd = true;

    world.Add<ProjectileComponent>(
        proj_e, ProjectileComponent{
                    .pending_velocity = cam_fwd * 26.0f + glm::vec3(0.0f, 2.2f, 0.0f),
                    .launched = false,
                    .age = 0.0f,
                });
    world.Add<RenderVisual>(proj_e, RenderVisual{
                                        .mesh = MeshKind::Sphere,
                                        .surface = MaterialSurface::Metal,
                                        .color = {0.18f, 0.85f, 1.0f, 0.18f},
                                        .uv_scale = 2.0f,
                                        .normal_scale = 0.75f,
                                        .metallic = 0.65f,
                                        .emissive_strength = 1.8f,
                                        .emissive_color = {0.18f, 0.85f, 1.0f},
                                        .is_projectile = true,
                                    });
    projectiles.push_back(proj_e);
  }

  /* Decay hit flashes and tracer lifetimes */
  for (auto [e, vis] : world.View<RenderVisual>()) {
    (void)e;
    if (vis.hit_flash > 0.0f) {
      vis.hit_flash = std::max(0.0f, vis.hit_flash - dt * 3.0f);
    }
  }
  for (auto &tr_rec : tracers) {
    tr_rec.remaining -= dt;
  }
  std::erase_if(tracers, [](const TracerRecord &t) { return t.remaining <= 0.0f; });

  /* Update player acoustic noise radius for AI PerceptionSystem */
  if (world.IsValid(player_entity) &&
      world.Has<mosaic::ai::PerceptionTargetComponent>(player_entity)) {
    auto &pt = world.Get<mosaic::ai::PerceptionTargetComponent>(player_entity);
    pt.noise_radius =
        ((sprinting && is_moving) || player_noise_timer > 0.0f) ? kPlayerNoiseRadius : 0.0f;
  }

  /* The audio module reads the listener pose from this entity after on_update. */
  if (!world.IsValid(listener_entity)) {
    listener_entity = world.Create();
    mosaic::ecs::AddTransform(world, listener_entity);
    world.Add<mosaic::ecs::AudioListenerComponent>(listener_entity);
    /* The loop follows the listener entity, so a world reset brings it back with it. */
    if (has_ambience) {
      auto &ambience = world.Add<mosaic::ecs::AudioSourceComponent>(listener_entity);
      ambience.path = kAmbiencePath;
      ambience.gain = kAmbienceGain;
      ambience.loop = true;
      ambience.stream = true;
      ambience.spatial = false;
      ambience.bus = mosaic::ecs::AudioBus::Music;
    }
  }
  auto &listener_tr = world.Get<mosaic::ecs::TransformComponent>(listener_entity);
  listener_tr.position = cam_pos;
  listener_tr.rotation = glm::quatLookAt(cam_fwd, cam_up);
  listener_tr.dirty = true;
  /* Physics bodies hold this frame's interpolated pose now. */
  mosaic::world::UpdateTransforms(world, frame.frame_index, true);
}

} /* namespace fps_sample */
