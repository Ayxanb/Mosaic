#include "tps_state.hpp"

#include <mosaic/base/path_arg.hpp>

namespace tps_sample {

mosaic::animation::AnimGraphAsset BuildTpsLocomotionGraph(f32 walk_speed, f32 sprint_speed) {
  using namespace mosaic::animation;
  AnimGraphAsset asset{};
  asset.variables = {
      {"speed", VarType::Float, {0.0f, 0.0f, 0.0f, 0.0f}},
      {"grounded", VarType::Bool, {1.0f, 0.0f, 0.0f, 0.0f}},
      {"jump", VarType::Trigger, {0.0f, 0.0f, 0.0f, 0.0f}},
  };

  GraphNode loco{};
  loco.kind = NodeKind::BlendSpace1D;
  loco.name = "Locomotion";
  loco.x_var = "speed";
  loco.loop = true;
  loco.samples_1d = {{"Idle", 0.0f}, {"Walk", walk_speed}, {"Run", sprint_speed}};

  GraphNode jump{};
  jump.kind = NodeKind::ClipSampler;
  jump.name = "Jump";
  jump.clip = "Jump";
  jump.loop = false;

  GraphNode sm{};
  sm.kind = NodeKind::StateMachine;
  sm.name = "BaseSM";
  sm.inputs = {0u, 1u};
  sm.default_state = 0u;
  sm.states.emplace_back("Grounded");
  sm.states.emplace_back("Airborne");

  TransitionDesc to_jump{};
  to_jump.from = 0u;
  to_jump.to = 1u;
  to_jump.conditions = {{"jump", Compare::TriggerSet, 0.0f}};
  to_jump.duration = 0.08f;
  sm.transitions.push_back(std::move(to_jump));

  TransitionDesc to_fall{};
  to_fall.from = 0u;
  to_fall.to = 1u;
  to_fall.conditions = {{"grounded", Compare::IsFalse, 0.0f}};
  to_fall.duration = 0.12f;
  sm.transitions.push_back(std::move(to_fall));

  TransitionDesc to_land{};
  to_land.from = 1u;
  to_land.to = 0u;
  to_land.conditions = {{"grounded", Compare::IsTrue, 0.0f}};
  to_land.duration = 0.15f;
  sm.transitions.push_back(std::move(to_land));

  GraphNode result{};
  result.kind = NodeKind::Result;
  result.name = "Result";
  result.inputs = {2u};

  asset.nodes.push_back(std::move(loco));
  asset.nodes.push_back(std::move(jump));
  asset.nodes.push_back(std::move(sm));
  asset.nodes.push_back(std::move(result));
  asset.result_node = 3u;
  return asset;
}

std::string ResolveContentDir(const char *argv0, std::string_view subdir) {
  auto probe = [](const std::filesystem::path &candidate) -> bool {
    std::error_code ec;
    return !candidate.empty() && std::filesystem::is_directory(candidate, ec) && !ec;
  };
  const std::filesystem::path rel_cwd = std::filesystem::path("content") / subdir;
  if (probe(rel_cwd)) {
    return std::string(mosaic::PathArg(rel_cwd).Utf8());
  }
  if (argv0 != nullptr && argv0[0] != '\0') {
    std::error_code ec;
    const std::filesystem::path exe_path =
        std::filesystem::absolute(std::filesystem::path(argv0), ec);
    if (!ec && exe_path.has_parent_path()) {
      const std::filesystem::path exe_rel = exe_path.parent_path() / "content" / subdir;
      if (probe(exe_rel)) {
        return std::string(mosaic::PathArg(exe_rel).Utf8());
      }
      /* Multi-config Windows generators (MSVC bin/<Config>/) place content in bin/content. */
      const std::filesystem::path exe_parent_rel =
          exe_path.parent_path().parent_path() / "content" / subdir;
      if (probe(exe_parent_rel)) {
        return std::string(mosaic::PathArg(exe_parent_rel).Utf8());
      }
    }
  }
  const std::filesystem::path rel_bin = std::filesystem::path("bin") / "content" / subdir;
  if (probe(rel_bin)) {
    return std::string(mosaic::PathArg(rel_bin).Utf8());
  }
  return std::string(mosaic::PathArg(rel_cwd).Utf8());
}

namespace {

/* The pack's mixamo/<stem> asset in the first format present; empty when there is none. */
std::string FindMixamoAsset(const mosaic::Assets &assets, std::string_view stem) {
  for (const std::string_view ext : {".fbx", ".glb", ".gltf"}) {
    std::string path = "mixamo/" + std::string(stem) + std::string(ext);
    if (const auto exists = assets.Exists(path); exists && *exists) {
      return path;
    }
  }
  return {};
}

void PlayCue(TpsSampleState &state, const char *path) {
  if (state.audio_runtime->IsInitialized()) {
    state.audio_runtime->PlayOneShot2D(path, 0.6f, mosaic::ecs::AudioBus::SFX);
  }
}

} /* namespace */

bool TryLoadMixamoCharacter(const mosaic::Assets &assets, MixamoCharacter &out,
                            std::vector<mosaic::assets::AnimationClip> &out_clips) {
  const std::string char_label = FindMixamoAsset(assets, "character");
  if (char_label.empty()) {
    std::fprintf(stderr, "[TPS] No mixamo/character asset in the pack (using mannequin).\n");
    return false;
  }
  auto mesh_res = mosaic::assets::LoadMesh(assets, char_label);

  if (!mesh_res) {
    std::fprintf(stderr, "[TPS] Failed to load Mixamo character '%s': %s\n", char_label.c_str(),
                 mesh_res.error().message.c_str());
    return false;
  }
  if (!mesh_res->skeleton.has_value() ||
      mesh_res->skin_weights.size() != mesh_res->vertices.size()) {
    std::fprintf(stderr, "[TPS] '%s' has no skeleton or skin weights (export With Skin).\n",
                 char_label.c_str());
    return false;
  }

  glm::vec3 min_p{1e9f};
  glm::vec3 max_p{-1e9f};
  for (const auto &v : mesh_res->vertices) {
    min_p = glm::min(min_p, glm::vec3{v.px, v.py, v.pz});
    max_p = glm::max(max_p, glm::vec3{v.px, v.py, v.pz});
  }
  const f32 height = std::max(max_p.y - min_p.y, 1e-3f);
  out.auto_scale = 1.80f / height;
  out.ground_offset_y = -min_p.y * out.auto_scale;
  const glm::vec3 center = 0.5f * (min_p + max_p);
  const glm::vec3 half_ext = 0.5f * (max_p - min_p) * 1.35f;
  out.aabb_min = center - half_ext;
  out.aabb_max = center + half_ext;

  if (!mesh_res->materials.empty()) {
    const auto &m0 = mesh_res->materials[0];
    out.base_color = glm::vec4{m0.base_color_factor[0], m0.base_color_factor[1],
                               m0.base_color_factor[2], m0.base_color_factor[3]};
    out.metallic = m0.metallic_factor;
    out.roughness = std::clamp(m0.roughness_factor, 0.15f, 0.95f);
  }

  const auto &skel = *mesh_res->skeleton;
  auto is_better_clip = [](const mosaic::assets::AnimationClip &a,
                           const mosaic::assets::AnimationClip &b) -> bool {
    const bool a_has_dur = a.duration > 1e-4f;
    const bool b_has_dur = b.duration > 1e-4f;
    if (a_has_dur != b_has_dur) {
      return a_has_dur;
    }
    if (a.tracks.size() != b.tracks.size()) {
      return a.tracks.size() > b.tracks.size();
    }
    return a.duration > b.duration;
  };
  auto load_named_clip = [&](std::string_view file_stem, const char *graph_name) -> bool {
    const std::string clip_path = FindMixamoAsset(assets, file_stem);
    if (clip_path.empty()) {
      return false;
    }
    auto clips_res = mosaic::assets::LoadAnimationClips(assets, clip_path, skel);
    if (!clips_res || clips_res->empty()) {
      std::fprintf(stderr, "[TPS] Could not load clip '%s': %s\n", clip_path.c_str(),
                   clips_res ? "no matching tracks" : clips_res.error().message.c_str());
      return false;
    }
    size_t best_idx = 0u;
    for (size_t i = 1u; i < clips_res->size(); ++i) {
      if (is_better_clip((*clips_res)[i], (*clips_res)[best_idx])) {
        best_idx = i;
      }
    }
    mosaic::assets::AnimationClip clip = std::move((*clips_res)[best_idx]);
    std::fprintf(stderr, "[TPS] Clip '%s' -> '%s': %.2fs, %zu/%u tracks\n", clip_path.c_str(),
                 graph_name, static_cast<double>(clip.duration), clip.tracks.size(),
                 skel.JointCount());
    clip.name = graph_name;
    out_clips.push_back(std::move(clip));
    return true;
  };

  out_clips.clear();
  const bool has_idle = load_named_clip("idle", "Idle");
  const bool has_walk = load_named_clip("walk", "Walk");
  const bool has_run = load_named_clip("run", "Run");
  const bool has_jump = load_named_clip("jump", "Jump");
  const bool has_fall = load_named_clip("fall", "Fall");
  const bool has_land = load_named_clip("land", "Land");

  if (!has_idle && !mesh_res->clips.empty()) {
    size_t best_idx = 0u;
    for (size_t i = 1u; i < mesh_res->clips.size(); ++i) {
      if (is_better_clip(mesh_res->clips[i], mesh_res->clips[best_idx])) {
        best_idx = i;
      }
    }
    mosaic::assets::AnimationClip clip = mesh_res->clips[best_idx];
    std::fprintf(stderr, "[TPS] Clip '%s' -> 'Idle': %.2fs, %zu/%u tracks\n",
                 std::filesystem::path(char_label).filename().string().c_str(),
                 static_cast<double>(clip.duration), clip.tracks.size(), skel.JointCount());
    clip.name = "Idle";
    out_clips.push_back(std::move(clip));
  }
  auto clone_clip_as = [&](const char *src_name, const char *dst_name) {
    for (const auto &c : out_clips) {
      if (c.name == src_name) {
        mosaic::assets::AnimationClip copy = c;
        copy.name = dst_name;
        out_clips.push_back(std::move(copy));
        return;
      }
    }
  };
  if (!has_walk) {
    clone_clip_as("Idle", "Walk");
  }
  if (!has_run) {
    clone_clip_as("Walk", "Run");
  }
  if (!has_jump) {
    clone_clip_as("Idle", "Jump");
  }
  if (!has_fall) {
    clone_clip_as("Jump", "Fall");
  }
  if (!has_land) {
    clone_clip_as("Idle", "Land");
  }

  out.bind_mesh = std::move(*mesh_res);
  out.skinned_verts = out.bind_mesh.vertices;
  out.clip_count = static_cast<u32>(out_clips.size());
  out.head_joint_index = U32_MAX;
  for (u32 j = 0u; j < out.bind_mesh.skeleton->JointCount(); ++j) {
    const std::string_view jname = out.bind_mesh.skeleton->joint_names[j];
    if (jname == "Head" || jname == "mixamorig:Head" || jname.ends_with(":Head")) {
      out.head_joint_index = j;
      break;
    }
  }
  out.loaded = true;

  std::fprintf(stderr, "[TPS] Loaded Mixamo character '%s' (%zu verts, %u bones, %u clips)\n",
               char_label.c_str(), out.bind_mesh.vertices.size(),
               out.bind_mesh.skeleton->JointCount(), out.clip_count);
  return true;
}

void SkinMixamoVertices(const mosaic::assets::LoadedMesh &bind_mesh,
                        const std::vector<glm::mat4> &palette,
                        std::vector<mosaic::assets::MeshVertex> &out_verts) {
  const size_t n = bind_mesh.vertices.size();
  out_verts.resize(n);
  if (palette.empty() || bind_mesh.skin_weights.size() != n) {
    out_verts = bind_mesh.vertices;
    return;
  }

  const size_t max_joint = palette.size();
  for (size_t i = 0; i < n; ++i) {
    const auto &src = bind_mesh.vertices[i];
    const auto &sw = bind_mesh.skin_weights[i];
    glm::mat4 skin(0.0f);
    f32 w_sum = 0.0f;
    for (int k = 0; k < 4; ++k) {
      const f32 w = static_cast<f32>(sw.weights[k]) * (1.0f / 255.0f);
      if (w <= 0.0f || sw.joints[k] >= max_joint) {
        continue;
      }
      skin += palette[sw.joints[k]] * w;
      w_sum += w;
    }
    if (w_sum <= 1e-4f) {
      skin = glm::mat4(1.0f);
    } else if (std::fabs(w_sum - 1.0f) > 1e-4f) {
      skin *= (1.0f / w_sum);
    }

    const glm::vec4 pos = skin * glm::vec4(src.px, src.py, src.pz, 1.0f);
    glm::vec3 nrm = glm::mat3(skin) * glm::vec3(src.nx, src.ny, src.nz);
    const f32 nlen = glm::length(nrm);
    if (nlen > 1e-5f) {
      nrm /= nlen;
    } else {
      nrm = {0.0f, 1.0f, 0.0f};
    }

    mosaic::assets::MeshVertex dst = src;
    dst.px = pos.x;
    dst.py = pos.y;
    dst.pz = pos.z;
    dst.nx = nrm.x;
    dst.ny = nrm.y;
    dst.nz = nrm.z;
    out_verts[i] = dst;
  }
}

namespace {

/* Turns perception results into the velocity the crowd solver steers toward. */
class SentinelSteeringSystem final : public mosaic::ecs::System {
public:
  [[nodiscard]] mosaic::ecs::SystemDescription Describe() const override {
    return {
        .name = "tps_sample.sentinel_steering",
        .reads = mosaic::ecs::ComponentIds<mosaic::ai::PerceptionComponent,
                                           mosaic::ecs::TransformComponent>(),
        .writes = mosaic::ecs::ComponentIds<SentinelBotComponent, mosaic::ai::CrowdAgentComponent,
                                            RenderVisual>(),
        .before = {"mosaic.ai.crowd_avoidance"},
        .after = {"mosaic.ai.perception"},
    };
  }

  void Execute(mosaic::ecs::SystemContext &ctx) override {
    for (auto [e, bot, perc, agent, tr, vis] :
         ctx.world->View<SentinelBotComponent, const mosaic::ai::PerceptionComponent,
                         mosaic::ai::CrowdAgentComponent, const mosaic::ecs::TransformComponent,
                         RenderVisual>()) {
      (void)e;
      bot.hover_phase += ctx.dt * 3.2f;
      const bool is_alerted = (perc.detected_target != mosaic::ecs::InvalidEntity);
      bot.alerted = is_alerted;
      if (bot.scatter_timer > 0.0f) {
        bot.scatter_timer = std::max(0.0f, bot.scatter_timer - ctx.dt);
        agent.max_speed = kSentinelChaseSpeed * 1.35f;
        agent.preferred_velocity = bot.scatter_dir * agent.max_speed;
      } else if (is_alerted) {
        glm::vec3 to_target = perc.last_known_target_pos - tr.position;
        to_target.y = 0.0f;
        const f32 dist = glm::length(to_target);
        agent.max_speed = kSentinelChaseSpeed;
        if (dist > kSentinelStandoff + 0.35f) {
          agent.preferred_velocity = (to_target / dist) * kSentinelChaseSpeed;
        } else if (dist < kSentinelStandoff - 0.55f && dist > 1e-4f) {
          agent.preferred_velocity = -(to_target / dist) * (kSentinelPatrolSpeed * 0.85f);
        } else {
          const glm::vec3 dir = (dist > 1e-4f) ? (to_target / dist) : glm::vec3(0.0f, 0.0f, -1.0f);
          const glm::vec3 strafe(-dir.z, 0.0f, dir.x);
          agent.preferred_velocity = strafe * (kSentinelPatrolSpeed * 0.65f);
        }
      } else {
        glm::vec3 to_wp = bot.waypoints[bot.current_waypoint] - tr.position;
        to_wp.y = 0.0f;
        if (glm::length(to_wp) < 0.85f) {
          bot.current_waypoint =
              (bot.current_waypoint + 1u) % static_cast<u32>(bot.waypoints.size());
        }
        glm::vec3 dir = bot.waypoints[bot.current_waypoint] - tr.position;
        dir.y = 0.0f;
        const f32 len = glm::length(dir);
        agent.max_speed = kSentinelPatrolSpeed;
        agent.preferred_velocity =
            (len > 1e-4f) ? (dir / len) * kSentinelPatrolSpeed : glm::vec3(0.0f);
      }

      if (is_alerted) {
        vis.color = {1.0f, 0.30f, 0.16f, 0.16f};
        vis.emissive_color = {1.0f, 0.28f, 0.14f};
        vis.emissive_strength = 3.6f;
      } else {
        vis.color = {0.14f, 0.88f, 0.96f, 0.16f};
        vis.emissive_color = {0.10f, 0.92f, 1.0f};
        vis.emissive_strength = 2.4f;
      }
    }
  }
};

/* Keeps sentinels inside the arena, hovering, and facing their heading. */
class SentinelPoseSystem final : public mosaic::ecs::System {
public:
  [[nodiscard]] mosaic::ecs::SystemDescription Describe() const override {
    return {
        .name = "tps_sample.sentinel_pose",
        .reads = mosaic::ecs::ComponentIds<mosaic::ai::PerceptionComponent,
                                           mosaic::ai::CrowdAgentComponent>(),
        .writes =
            mosaic::ecs::ComponentIds<SentinelBotComponent, mosaic::ecs::TransformComponent>(),
        .after = {"mosaic.ai.crowd_avoidance"},
    };
  }

  void Execute(mosaic::ecs::SystemContext &ctx) override {
    for (auto [e, bot, perc, agent, tr] :
         ctx.world
             ->View<SentinelBotComponent, const mosaic::ai::PerceptionComponent,
                    const mosaic::ai::CrowdAgentComponent, mosaic::ecs::TransformComponent>()) {
      (void)e;
      tr.position.x = std::clamp(tr.position.x, -kArenaClampBound, kArenaClampBound);
      tr.position.z = std::clamp(tr.position.z, -kArenaClampBound, kArenaClampBound);
      tr.position.y = kSentinelHeight + std::sin(bot.hover_phase) * 0.14f;

      glm::vec3 look_dir{0.0f};
      if (bot.alerted) {
        look_dir = perc.last_known_target_pos - tr.position;
        look_dir.y = 0.0f;
      } else {
        look_dir = glm::vec3(agent.resolved_velocity.x, 0.0f, agent.resolved_velocity.z);
      }
      if (glm::dot(look_dir, look_dir) > 1e-4f) {
        const f32 yaw = std::atan2(-look_dir.x, -look_dir.z);
        tr.rotation = glm::angleAxis(yaw, glm::vec3(0.0f, 1.0f, 0.0f));
      }
      tr.dirty = true;
    }
  }
};

} /* namespace */

mosaic::VoidResult RegisterSentinelSystems(mosaic::ecs::EcsRuntime &runtime) {
  MOSAIC_TRY(runtime.RegisterSystem(std::make_unique<SentinelSteeringSystem>()));
  return runtime.RegisterSystem(std::make_unique<SentinelPoseSystem>());
}

void ApplyPlayerAnimation(TpsSampleState &state) {
  auto &world = state.ecs_runtime.GetWorld();
  state.skin_palette_copy.clear();
  if (state.mixamo.loaded) {
    if (world.IsValid(state.player_entity) &&
        world.Has<mosaic::ecs::SkeletonComponent>(state.player_entity)) {
      auto &skel_c = world.Get<mosaic::ecs::SkeletonComponent>(state.player_entity);
      if (auto *ag = world.TryGet<mosaic::ecs::AnimationGraphComponent>(state.player_entity)) {
        for (const mosaic::animation::AnimNotify &nev : ag->context.notifies) {
          if (nev.slot != "upper_body")
            continue;
          state.last_notify_name = nev.name;
          state.notify_banner_timer = 2.5f;
          if (state.audio_runtime->IsInitialized()) {
            mosaic::audio::OneShot3DDesc cue{};
            cue.asset_path = "audio/chime.wav";
            cue.position = state.player_pos;
            cue.bus = mosaic::ecs::AudioBus::SFX;
            cue.gain = 0.75f;
            state.audio_runtime->PlayOneShot3D(cue);
          }
        }

        if (state.mixamo.head_joint_index != U32_MAX &&
            ag->context.output.Size() == skel_c.skeleton.JointCount()) {
          const f32 skel_y = state.feet_y + state.mixamo.ground_offset_y;
          glm::mat4 char_world = glm::translate(
              glm::mat4(1.0f), glm::vec3(state.player_pos.x, skel_y, state.player_pos.z));
          char_world = glm::rotate(char_world, state.char_yaw + kCharacterModelYawOffset,
                                   glm::vec3(0.0f, 1.0f, 0.0f));
          char_world = glm::scale(char_world, glm::vec3(state.mixamo.auto_scale));
          const glm::mat4 skel_world = char_world * skel_c.skeleton.global_inverse;
          const glm::vec3 aim_world =
              state.player_pos + glm::vec3(0.0f, state.eye_height, 0.0f) + state.cam_fwd * 12.0f;
          const glm::vec3 aim_model =
              glm::vec3(glm::inverse(skel_world) * glm::vec4(aim_world, 1.0f));
          mosaic::animation::SolveLookAt(skel_c.skeleton, ag->context.output,
                                         state.mixamo.head_joint_index, aim_model,
                                         mosaic::animation::kImportedRigForward, 0.45f, 0.7f);
          mosaic::animation::BuildSkinningPalette(skel_c.skeleton, ag->context.output,
                                                  skel_c.current_palette);
        }
      }
      state.skin_palette_copy = skel_c.current_palette;
      state.skin_palette_dirty = true;
    }
  }
}

void RunOnFixedUpdate(TpsSampleState &state, mosaic::RuntimeHost &host, f64 fixed_dt) {
  PROFILE_SCOPE("TpsSample::FixedUpdate");
  auto &world = state.ecs_runtime.GetWorld();
  const f32 fdt = static_cast<f32>(fixed_dt);
  /* The host has already run this step's modules: locomotion, physics,
     animation, and AI. React to the results here. */
  state.alerted_sentinel_count = 0u;
  for (auto [e, bot] : world.View<const SentinelBotComponent>()) {
    (void)e;
    state.alerted_sentinel_count += bot.alerted ? 1u : 0u;
  }
  ApplyPlayerAnimation(state);

  for (const mosaic::physics::TriggerEvent &ev : state.physics_scene->TriggerEvents()) {
    const BoostPadHandles *hit_pad = nullptr;
    for (const auto &pad : state.boost_pads) {
      if (ev.trigger_entity == pad.trigger) {
        hit_pad = &pad;
        break;
      }
    }
    if (hit_pad == nullptr) {
      continue;
    }
    if (ev.phase == mosaic::physics::TriggerPhase::Enter) {
      ++state.boost_hits;
      state.boost_zone_timer = 1.25f;
      if (ev.other_entity == state.player_entity && world.IsValid(state.player_entity) &&
          world.Has<mosaic::ecs::CharacterControllerComponent>(state.player_entity)) {
        auto &cc = world.Get<mosaic::ecs::CharacterControllerComponent>(state.player_entity);
        cc.velocity.y = std::max(cc.velocity.y, hit_pad->launch_vy);
        cc.grounded = false;
        state.char_vel.y = std::max(state.char_vel.y, hit_pad->launch_vy);
        state.char_grounded = false;
        state.player_in_boost_zone = true;
      } else if (world.IsValid(ev.other_entity) &&
                 world.Has<mosaic::ecs::RigidbodyComponent>(ev.other_entity)) {
        const auto &rb = world.Get<mosaic::ecs::RigidbodyComponent>(ev.other_entity);
        if (rb.motion_type == mosaic::ecs::MotionType::Dynamic) {
          state.physics_scene->AddImpulse(world, ev.other_entity,
                                          glm::vec3(0.0f, kBoostPadImpulseY, 0.0f));
        }
      }
      if (world.IsValid(hit_pad->visual) && world.Has<RenderVisual>(hit_pad->visual)) {
        world.Get<RenderVisual>(hit_pad->visual).hit_flash = 1.0f;
      }
      if (state.audio_runtime->IsInitialized()) {
        mosaic::audio::OneShot3DDesc cue{};
        cue.asset_path = "audio/chime.wav";
        cue.position = hit_pad->pos;
        cue.bus = mosaic::ecs::AudioBus::SFX;
        cue.gain = 0.85f;
        state.audio_runtime->PlayOneShot3D(cue);
      }
    } else if (ev.phase == mosaic::physics::TriggerPhase::Stay) {
      if (ev.other_entity == state.player_entity) {
        state.player_in_boost_zone = true;
      }
    } else if (ev.phase == mosaic::physics::TriggerPhase::Exit) {
      if (ev.other_entity == state.player_entity) {
        state.player_in_boost_zone = false;
      }
    }
  }

  for (u32 p = 0u; p < kPendulumCount; ++p) {
    const auto pe = state.pendulums[p];
    if (!world.IsValid(pe) || !world.Has<mosaic::ecs::TransformComponent>(pe)) {
      continue;
    }
    const glm::vec3 ball_pos = world.Get<mosaic::ecs::TransformComponent>(pe).position;
    const glm::vec3 ball_vel = state.physics_scene->LinearVelocity(world, pe);
    const f32 horiz_speed = std::hypot(ball_vel.x, ball_vel.z);

    state.pendulum_nudge_timers[p] = std::max(0.0f, state.pendulum_nudge_timers[p] - fdt);
    if (horiz_speed < 2.6f && state.pendulum_nudge_timers[p] <= 0.0f) {
      f32 dir_x = state.pendulum_nudge_signs[p];
      if (std::fabs(ball_vel.x) > 0.25f) {
        dir_x = (ball_vel.x >= 0.0f) ? 1.0f : -1.0f;
      } else {
        dir_x = (ball_pos.x > kPendulumAnchors[p].x) ? -1.0f : 1.0f;
      }
      state.physics_scene->AddImpulse(world, pe, glm::vec3(dir_x * 64.0f, 0.0f, 0.0f));
      state.pendulum_nudge_signs[p] = -dir_x;
      state.pendulum_nudge_timers[p] = 0.90f;
    }

    state.pendulum_launch_timers[p] += fdt;
    if (state.pendulum_launch_timers[p] >= kPendulumLaunchInterval) {
      state.pendulum_launch_timers[p] -= kPendulumLaunchInterval;
      static constexpr std::array<glm::vec3, 3> kLaunchPalette = {{
          {0.15f, 0.92f, 1.0f},
          {1.0f, 0.78f, 0.22f},
          {1.0f, 0.22f, 0.68f},
      }};
      const glm::vec3 glow = kLaunchPalette[state.pendulum_launch_index % kLaunchPalette.size()];
      const f32 z_bias = ((state.pendulum_launch_index % 2u) == 0u) ? 0.68f : -0.68f;
      ++state.pendulum_launch_index;

      glm::vec3 horiz_dir{ball_vel.x, 0.0f, ball_vel.z};
      if (glm::dot(horiz_dir, horiz_dir) < 0.09f) {
        horiz_dir = glm::vec3((p == 0u) ? 1.0f : -1.0f, 0.0f, z_bias);
      } else {
        horiz_dir = glm::normalize(horiz_dir);
        horiz_dir.z += z_bias;
      }
      horiz_dir = glm::normalize(horiz_dir);

      const glm::vec3 spawn_pos = ball_pos + horiz_dir * 0.80f;
      const glm::vec3 launch_vel = horiz_dir * 14.5f + glm::vec3(0.0f, 3.6f, 0.0f);
      (void)SpawnLightingBall(world, state.projectiles, spawn_pos, launch_vel, glow);
    }
  }

  for (auto [e, proj] : world.View<ProjectileComponent>()) {
    if (!proj.launched) {
      state.physics_scene->SetLinearVelocity(world, e, proj.pending_velocity);
      proj.launched = true;
    }
    proj.age += fdt;
  }
  mosaic::world::UpdateTransforms(world, host.FrameState().fixed_step_count, false);
}

void RunOnUpdate(TpsSampleState &state, mosaic::RuntimeHost &host,
                 const mosaic::RuntimeFrameState &frame) {
  state.cpu_profile_frame_open = true;
  PROFILE_SCOPE("TpsSample::Update");

  const f32 dt = std::min(static_cast<f32>(frame.frame_dt), 0.05f);
  state.frame_time_history.PushFrameMs(static_cast<f32>(frame.frame_dt * 1000.0));
  state.frame_percentiles = state.frame_time_history.ComputePercentiles();
  state.elapsed_time += dt;
  state.boost_zone_timer = std::max(0.0f, state.boost_zone_timer - dt);
  state.player_noise_timer = std::max(0.0f, state.player_noise_timer - dt);
  state.notify_banner_timer = std::max(0.0f, state.notify_banner_timer - dt);
  auto &world = state.ecs_runtime.GetWorld();

  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::Escape)) {
    if (mosaic::input::IsCursorLocked()) {
      mosaic::input::SetCursorLocked(false);
    } else {
      if (state.cpu_profile_frame_open) {
        state.cpu_profile_frame_open = false;
      }
      host.RequestExit(0);
      return;
    }
  }
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::F1)) {
    state.debug_draw_enabled = !state.debug_draw_enabled;
  }
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::F2)) {
    state.bloom_enabled = !state.bloom_enabled;
  }
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::F3)) {
    state.clustered_lights_enabled = !state.clustered_lights_enabled;
  }
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::F4)) {
    state.ssao_enabled = !state.ssao_enabled;
  }
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::F5)) {
    state.gpu_culling_enabled = !state.gpu_culling_enabled;
  }
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::F6)) {
    state.ibl_enabled = !state.ibl_enabled;
  }
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::F7) ||
      mosaic::input::IsKeyPressed(mosaic::input::Keys::O)) {
    state.sun_orbit_enabled = !state.sun_orbit_enabled;
    if (!state.sun_orbit_enabled) {
      state.BindActivePresetIbl();
    }
  }
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::F8) ||
      mosaic::input::IsKeyPressed(mosaic::input::Keys::L)) {
    state.active_lighting_preset = (state.active_lighting_preset + 1u) % kLightingPresetCount;
    state.cached_light_preset = U32_MAX;
    state.BindActivePresetIbl();
  }
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::F9) ||
      mosaic::input::IsKeyPressed(mosaic::input::Keys::T)) {
    state.aa_mode = NextAntiAliasingMode(state.aa_mode);
  }
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::P)) {
    state.active_viewpoint =
        (state.active_viewpoint + 1u) % static_cast<u32>(kShowcaseViewpoints.size());
    const auto &vp = kShowcaseViewpoints[state.active_viewpoint];
    state.physics_scene->Teleport(world, state.player_entity, vp.pos,
                                  glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    state.player_pos = vp.pos;
    state.cam_yaw = vp.yaw;
    state.cam_pitch = vp.pitch;
    /* Showcase viewpoints pose the character facing the camera. */
    state.char_yaw = WrapAngleRad(vp.yaw + std::numbers::pi_v<f32>);
    state.current_arm_dist = state.cam_dist;
  }
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::F11) ||
      mosaic::input::IsKeyPressed(mosaic::input::Keys::V)) {
    state.tessellation_enabled = !state.tessellation_enabled;
    state.materials_dirty = true;
  }
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::F12) ||
      mosaic::input::IsKeyPressed(mosaic::input::Keys::M)) {
    state.parallax_enabled = !state.parallax_enabled;
    state.materials_dirty = true;
  }
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::LBracket)) {
    state.cas_sharpness = std::clamp(state.cas_sharpness - 0.10f, 0.0f, 1.0f);
  }
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::RBracket)) {
    state.cas_sharpness = std::clamp(state.cas_sharpness + 0.10f, 0.0f, 1.0f);
  }
  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::H)) {
    state.show_hud = !state.show_hud;
  }

  if (mosaic::input::IsKeyPressed(mosaic::input::Keys::R)) {
    state.physics_scene->ResetWorld(world);
    state.listener_entity = mosaic::ecs::InvalidEntity;
    world = mosaic::ecs::World{};
    state.projectiles.clear();
    state.tracers.clear();
    state.score = 0u;
    state.boost_hits = 0u;
    state.alerted_sentinel_count = 0u;
    state.player_noise_timer = 0.0f;
    state.pendulum_nudge_timers = {0.0f, 0.0f};
    state.pendulum_nudge_signs = {1.0f, -1.0f};
    state.pendulum_launch_timers = {0.0f, 1.4f};
    state.pendulum_launch_index = 0u;
    state.player_in_boost_zone = false;
    state.boost_zone_timer = 0.0f;
    state.hitmarker_timer = 0.0f;
    state.active_viewpoint = 0u;
    state.cam_yaw = 0.0f;
    state.cam_pitch = -0.14f;
    state.char_yaw = std::numbers::pi_v<f32>;
    state.pivot_height = 0.88f;
    state.current_arm_dist = state.cam_dist;
    state.ApplyArenaHandles(SpawnArenaAndPlayer(world, state.sphere_mesh, state.pendulum_material));
    state.materials_dirty = true;
    state.material_cursor = 0u;
    state.cached_light_preset = U32_MAX;
    state.AttachPlayerAnim(world, state.player_entity);
    mosaic::world::UpdateTransforms(world, frame.frame_index, true);
  }

  const bool cursor_locked = mosaic::input::IsCursorLocked();
  if (!cursor_locked && mosaic::input::IsButtonPressed(mosaic::input::Buttons::Left)) {
    mosaic::input::SetCursorLocked(true);
  }

  if (cursor_locked) {
    f32 mdx = 0.0f;
    f32 mdy = 0.0f;
    mosaic::input::GetMouseDeltaF(&mdx, &mdy);
    state.cam_yaw -= mdx * kMouseSensitivity;
    state.cam_pitch = std::clamp(state.cam_pitch - mdy * kMouseSensitivity, glm::radians(-65.0f),
                                 glm::radians(45.0f));
  }
  const i32 wheel = mosaic::input::GetMouseWheelDelta();
  if (wheel != 0) {
    state.target_cam_dist =
        std::clamp(state.target_cam_dist - (static_cast<f32>(wheel) / 120.0f) * 0.55f, 2.0f, 8.5f);
  }
  state.cam_dist += (state.target_cam_dist - state.cam_dist) * std::min(1.0f, dt * 12.0f);

  const glm::vec3 flat_fwd{-std::sin(state.cam_yaw), 0.0f, -std::cos(state.cam_yaw)};
  const glm::vec3 flat_right{std::cos(state.cam_yaw), 0.0f, -std::sin(state.cam_yaw)};
  const glm::vec3 cam_fwd = glm::normalize(glm::vec3{
      -std::sin(state.cam_yaw) * std::cos(state.cam_pitch),
      std::sin(state.cam_pitch),
      -std::cos(state.cam_yaw) * std::cos(state.cam_pitch),
  });
  const glm::vec3 cam_right = glm::normalize(glm::cross(cam_fwd, glm::vec3(0.0f, 1.0f, 0.0f)));
  const glm::vec3 cam_up = glm::normalize(glm::cross(cam_right, cam_fwd));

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
  state.sprinting = !crouching && (mosaic::input::IsKeyDown(mosaic::input::Keys::LShift) ||
                                   mosaic::input::IsKeyDown(mosaic::input::Keys::RShift) ||
                                   mosaic::input::IsKeyDown(mosaic::input::Keys::Shift));
  const f32 speed =
      crouching ? (kWalkSpeed * 0.58f) : (state.sprinting ? kSprintSpeed : kWalkSpeed);

  state.is_moving = false;
  bool jumped_this_frame = false;
  if (world.IsValid(state.player_entity) &&
      world.Has<mosaic::ecs::CharacterControllerComponent>(state.player_entity)) {
    auto &cc = world.Get<mosaic::ecs::CharacterControllerComponent>(state.player_entity);
    cc.want_crouch = crouching;

    if (glm::dot(move_dir, move_dir) > 1e-4f) {
      const glm::vec3 wish = glm::normalize(move_dir) * speed;
      cc.velocity.x = wish.x;
      cc.velocity.z = wish.z;
      state.is_moving = true;
    } else {
      cc.velocity.x *= std::max(0.0f, 1.0f - 12.0f * dt);
      cc.velocity.z *= std::max(0.0f, 1.0f - 12.0f * dt);
    }

    if ((cc.grounded || cc.coyote_timer > 0.0f) &&
        state.actions->ConsumeBufferedAction(state.jump_action_id, kJumpBufferWindowSec)) {
      cc.velocity.y = kJumpSpeed;
      PlayCue(state, "audio/jump.wav");
      jumped_this_frame = true;
    }
  }

  f32 cap_half = 0.90f;
  if (world.IsValid(state.player_entity) &&
      world.Has<mosaic::ecs::CharacterControllerComponent>(state.player_entity) &&
      world.Has<mosaic::ecs::TransformComponent>(state.player_entity)) {
    const auto &cc = world.Get<mosaic::ecs::CharacterControllerComponent>(state.player_entity);
    const auto &tr = world.Get<mosaic::ecs::TransformComponent>(state.player_entity);
    state.player_pos = tr.position;
    state.char_vel = cc.velocity;
    state.char_grounded = cc.grounded;
    state.char_crouching = cc.is_crouching;
    cap_half = (state.char_crouching ? cc.crouch_half_height : cc.half_height) + cc.radius;

    if (!state.was_grounded && state.char_grounded) {
      state.landing_kick = 0.10f;
      PlayCue(state, "audio/land.wav");
    }
    state.was_grounded = state.char_grounded;
  }
  state.feet_y = state.player_pos.y - cap_half;

  const f32 target_eye = state.char_crouching ? 0.22f : kPlayerEyeOffset;
  state.eye_height += (target_eye - state.eye_height) * std::min(1.0f, dt * 12.0f);
  state.landing_kick = std::max(0.0f, state.landing_kick - dt * 0.75f);

  if (state.is_moving) {
    state.bob_phase += dt * (state.sprinting ? 8.2f : (state.char_crouching ? 4.0f : 5.2f));
  }
  state.recoil = std::max(0.0f, state.recoil - dt * 5.5f);
  state.hitmarker_timer = std::max(0.0f, state.hitmarker_timer - dt * 4.5f);

  if (glm::dot(move_dir, move_dir) > 1e-4f) {
    const glm::vec3 md = glm::normalize(move_dir);
    const f32 target_yaw = std::atan2(-md.x, -md.z);
    const f32 delta = WrapAngleRad(target_yaw - state.char_yaw);
    state.char_yaw = WrapAngleRad(state.char_yaw + delta * std::min(1.0f, dt * 12.0f));
  } else if (state.recoil > 0.1f) {
    const f32 aim_yaw = std::atan2(-flat_fwd.x, -flat_fwd.z);
    const f32 delta = WrapAngleRad(aim_yaw - state.char_yaw);
    state.char_yaw = WrapAngleRad(state.char_yaw + delta * std::min(1.0f, dt * 14.0f));
  }

  if (world.IsValid(state.player_entity) &&
      world.Has<mosaic::animation::LocomotionComponent>(state.player_entity)) {
    auto &loco = world.Get<mosaic::animation::LocomotionComponent>(state.player_entity);
    loco.velocity = state.char_vel;
    loco.grounded = state.char_grounded;
    loco.crouching = state.char_crouching;
    loco.target_yaw = state.char_yaw;
    if (jumped_this_frame) {
      loco.jump_requested = true;
    }

    if (auto *ag = world.TryGet<mosaic::ecs::AnimationGraphComponent>(state.player_entity)) {
      const f32 horiz =
          std::sqrt(state.char_vel.x * state.char_vel.x + state.char_vel.z * state.char_vel.z);
      const f32 ref_speed =
          (horiz > (kWalkSpeed + kSprintSpeed) * 0.5f) ? kSprintSpeed : kWalkSpeed;
      const f32 play_rate = (horiz > 0.1f) ? std::clamp(horiz / ref_speed, 0.65f, 1.35f) : 1.0f;
      ag->context.SetFloat("play_rate", play_rate);
    }
  }

  if (state.mixamo.loaded && world.IsValid(state.player_entity)) {
    if (auto *ag = world.TryGet<mosaic::ecs::AnimationGraphComponent>(state.player_entity)) {
      if (jumped_this_frame) {
        mosaic::animation::PlayMontage(ag->context, "upper_body", "Jump", 0.08f, 0.15f, 1.0f,
                                       false);
        mosaic::animation::AddMontageNotify(ag->context, "upper_body", "JumpApex", 0.12f);
      } else if (mosaic::input::IsKeyPressed(mosaic::input::Keys::E) &&
                 !state.mixamo_clips.empty()) {
        const std::string_view clip_name = (state.mixamo_clips.size() > 3u)
                                               ? state.mixamo_clips[3].name
                                               : state.mixamo_clips[0].name;
        mosaic::animation::PlayMontage(ag->context, "upper_body", clip_name, 0.10f, 0.18f, 1.0f,
                                       false);
        mosaic::animation::AddMontageNotify(ag->context, "upper_body", "ActionCue", 0.15f);
      }
    }
  }

  if (state.skin_palette_dirty && !state.using_gpu_skinning && state.mixamo_mesh.IsValid() &&
      state.rhi) {
    SkinMixamoVertices(state.mixamo.bind_mesh, state.skin_palette_copy, state.mixamo.skinned_verts);
    (void)state.gpu_scene.UpdateMeshVertices(*state.rhi, state.mixamo_mesh,
                                             state.mixamo.skinned_verts);
  }
  state.skin_palette_dirty = false;

  const f32 target_pivot_height = state.char_crouching ? 0.52f : 0.88f;
  state.pivot_height += (target_pivot_height - state.pivot_height) * std::min(1.0f, dt * 10.0f);
  const glm::vec3 pivot = state.player_pos +
                          glm::vec3(0.0f, state.pivot_height - state.landing_kick, 0.0f) +
                          cam_right * 0.42f;
  f32 target_arm_dist = state.cam_dist;
  {
    std::array<mosaic::physics::RayHit, 16> cam_hits{};
    const u32 cam_hit_count =
        state.physics_scene->RayCastAll(pivot, -cam_fwd, state.cam_dist, cam_hits);
    for (u32 i = 0u; i < cam_hit_count; ++i) {
      const auto &hit = cam_hits[i];
      if (!world.IsValid(hit.entity) || hit.entity == state.player_entity) {
        continue;
      }
      if (const auto *col = world.TryGet<mosaic::ecs::ColliderComponent>(hit.entity);
          col != nullptr && col->is_trigger) {
        continue;
      }
      if (const auto *rb = world.TryGet<mosaic::ecs::RigidbodyComponent>(hit.entity);
          rb != nullptr && rb->is_sensor) {
        continue;
      }
      if (const auto *vis = world.TryGet<RenderVisual>(hit.entity);
          vis != nullptr &&
          (!vis->blocks_camera || vis->blend_mode != mosaic::gfx::MaterialBlendMode::Opaque)) {
        continue;
      }
      target_arm_dist = std::max(0.45f, hit.distance - 0.25f);
      break;
    }
  }
  if (target_arm_dist < state.current_arm_dist) {
    state.current_arm_dist = target_arm_dist;
  } else {
    state.current_arm_dist +=
        (target_arm_dist - state.current_arm_dist) * std::min(1.0f, dt * 8.0f);
  }
  state.cam_pos = pivot - cam_fwd * state.current_arm_dist;
  state.cam_pos.y = std::max(state.cam_pos.y, 0.35f);
  state.cam_fwd = cam_fwd;
  state.cam_up = cam_up;

  {
    const f32 t = state.elapsed_time;
    if (world.IsValid(state.reactor_core_entity) &&
        world.Has<mosaic::ecs::TransformComponent>(state.reactor_core_entity)) {
      auto &ctr = world.Get<mosaic::ecs::TransformComponent>(state.reactor_core_entity);
      const f32 s = 1.50f + 0.10f * std::sin(t * 3.1f);
      ctr.scale = {s, s, s};
      ctr.rotation = glm::angleAxis(t * 0.70f, glm::vec3(0.0f, 1.0f, 0.0f));
      ctr.dirty = true;
    }
    if (world.IsValid(state.spire_beacon_entity) &&
        world.Has<mosaic::ecs::TransformComponent>(state.spire_beacon_entity)) {
      auto &btr = world.Get<mosaic::ecs::TransformComponent>(state.spire_beacon_entity);
      btr.position.y = 15.20f + std::sin(t * 2.1f) * 0.26f;
      btr.rotation = glm::angleAxis(-t * 0.90f, glm::vec3(0.0f, 1.0f, 0.0f));
      btr.dirty = true;
    }
    if (world.IsValid(state.spire_ring_outer) &&
        world.Has<mosaic::ecs::TransformComponent>(state.spire_ring_outer)) {
      auto &tr = world.Get<mosaic::ecs::TransformComponent>(state.spire_ring_outer);
      tr.rotation = glm::angleAxis(glm::radians(12.0f), glm::vec3(1.0f, 0.0f, 0.0f)) *
                    glm::angleAxis(t * 0.45f, glm::vec3(0.0f, 1.0f, 0.0f));
      tr.dirty = true;
    }
    if (world.IsValid(state.spire_ring_mid) &&
        world.Has<mosaic::ecs::TransformComponent>(state.spire_ring_mid)) {
      auto &tr = world.Get<mosaic::ecs::TransformComponent>(state.spire_ring_mid);
      tr.rotation = glm::angleAxis(glm::radians(-22.0f), glm::vec3(0.0f, 0.0f, 1.0f)) *
                    glm::angleAxis(-t * 0.85f, glm::vec3(0.0f, 1.0f, 0.0f));
      tr.dirty = true;
    }
    if (world.IsValid(state.spire_ring_inner) &&
        world.Has<mosaic::ecs::TransformComponent>(state.spire_ring_inner)) {
      auto &tr = world.Get<mosaic::ecs::TransformComponent>(state.spire_ring_inner);
      tr.rotation = glm::angleAxis(t * 1.40f, glm::vec3(1.0f, 0.0f, 0.0f));
      tr.dirty = true;
    }
  }

  const glm::vec3 muzzle_pos = state.player_pos +
                               glm::vec3(0.0f, state.char_crouching ? 0.35f : 0.55f, 0.0f) +
                               cam_right * 0.32f + cam_fwd * 0.45f;

  if (cursor_locked && mosaic::input::IsButtonPressed(mosaic::input::Buttons::Left)) {
    state.recoil = 1.0f;
    state.player_noise_timer = 0.45f;
    std::array<mosaic::physics::RayHit, 16> hits{};
    const u32 hit_count = state.physics_scene->RayCastAll(state.cam_pos, cam_fwd, 160.0f, hits);
    bool found_hit = false;
    mosaic::physics::RayHit first_hit{};
    for (u32 i = 0u; i < hit_count; ++i) {
      const auto &h = hits[i];
      if (!world.IsValid(h.entity) || h.entity == state.player_entity) {
        continue;
      }
      if (const auto *col = world.TryGet<mosaic::ecs::ColliderComponent>(h.entity);
          col != nullptr && col->is_trigger) {
        continue;
      }
      if (const auto *rb = world.TryGet<mosaic::ecs::RigidbodyComponent>(h.entity);
          rb != nullptr && rb->is_sensor) {
        continue;
      }
      first_hit = h;
      found_hit = true;
      break;
    }
    if (found_hit) {
      state.tracers.push_back(TracerRecord{
          .start = muzzle_pos,
          .end = first_hit.point,
          .hit_normal = first_hit.normal,
          .has_hit = true,
          .remaining = 0.55f,
      });
      bool scored = false;
      if (world.IsValid(first_hit.entity) &&
          world.Has<mosaic::ecs::RigidbodyComponent>(first_hit.entity)) {
        const auto &rb = world.Get<mosaic::ecs::RigidbodyComponent>(first_hit.entity);
        if (rb.motion_type == mosaic::ecs::MotionType::Dynamic) {
          state.physics_scene->AddImpulse(world, first_hit.entity,
                                          cam_fwd * 28.0f + glm::vec3(0.0f, 4.5f, 0.0f));
          state.hitmarker_timer = 1.0f;
          state.score += 100u;
          scored = true;
        }
      }
      if (world.IsValid(first_hit.entity) && world.Has<SentinelBotComponent>(first_hit.entity)) {
        auto &bot = world.Get<SentinelBotComponent>(first_hit.entity);
        if (world.Has<mosaic::ecs::TransformComponent>(first_hit.entity)) {
          auto &btr = world.Get<mosaic::ecs::TransformComponent>(first_hit.entity);
          glm::vec3 away = btr.position - state.player_pos;
          away.y = 0.0f;
          const f32 away_len = glm::length(away);
          bot.scatter_dir = (away_len > 1e-4f) ? (away / away_len) : glm::vec3(1.0f, 0.0f, 0.0f);
          btr.position += bot.scatter_dir * 0.65f;
          btr.dirty = true;
        }
        bot.scatter_timer = 1.0f;
        bot.alerted = false;
        if (world.Has<mosaic::ai::PerceptionComponent>(first_hit.entity)) {
          auto &perc = world.Get<mosaic::ai::PerceptionComponent>(first_hit.entity);
          perc.detected_target = mosaic::ecs::InvalidEntity;
          perc.time_since_seen = 1e6f;
          perc.has_line_of_sight = false;
        }
        state.hitmarker_timer = 1.0f;
        state.score += 150u;
        scored = true;
      }
      if (world.IsValid(first_hit.entity) && world.Has<RenderVisual>(first_hit.entity)) {
        auto &vis = world.Get<RenderVisual>(first_hit.entity);
        vis.hit_flash = 1.0f;
        if (!scored && vis.is_target) {
          state.hitmarker_timer = 1.0f;
          state.score += 100u;
        }
      }
    } else {
      state.tracers.push_back(TracerRecord{
          .start = muzzle_pos,
          .end = state.cam_pos + cam_fwd * 110.0f,
          .hit_normal = {0.0f, 1.0f, 0.0f},
          .has_hit = false,
          .remaining = 0.45f,
      });
    }
  }

  if (cursor_locked && mosaic::input::IsButtonPressed(mosaic::input::Buttons::Right)) {
    state.recoil = 1.0f;
    state.player_noise_timer = 0.45f;
    (void)SpawnLightingBall(world, state.projectiles, muzzle_pos + cam_fwd * 0.25f,
                            cam_fwd * 28.0f + glm::vec3(0.0f, 2.4f, 0.0f),
                            glm::vec3(0.18f, 0.92f, 1.0f));
  }

  for (auto [e, vis] : world.View<RenderVisual>()) {
    (void)e;
    if (vis.hit_flash > 0.0f) {
      vis.hit_flash = std::max(0.0f, vis.hit_flash - dt * 3.0f);
    }
  }
  for (auto &tr_rec : state.tracers) {
    tr_rec.remaining -= dt;
  }
  std::erase_if(state.tracers, [](const TracerRecord &t) { return t.remaining <= 0.0f; });

  if (world.IsValid(state.player_entity) &&
      world.Has<mosaic::ai::PerceptionTargetComponent>(state.player_entity)) {
    auto &pt = world.Get<mosaic::ai::PerceptionTargetComponent>(state.player_entity);
    pt.noise_radius = ((state.sprinting && state.is_moving) || state.player_noise_timer > 0.0f)
                          ? kPlayerNoiseRadius
                          : 0.0f;
  }
  /* The audio module reads the listener pose from this entity after on_update. */
  if (!world.IsValid(state.listener_entity)) {
    state.listener_entity = world.Create();
    mosaic::ecs::AddTransform(world, state.listener_entity);
    world.Add<mosaic::ecs::AudioListenerComponent>(state.listener_entity);
  }
  auto &listener_tr = world.Get<mosaic::ecs::TransformComponent>(state.listener_entity);
  listener_tr.position = state.cam_pos;
  listener_tr.rotation = glm::quatLookAt(cam_fwd, cam_up);
  listener_tr.dirty = true;
  mosaic::world::UpdateTransforms(world, frame.frame_index, true);

  state.fps_accum_time += dt;
  ++state.fps_accum_frames;
  if (state.fps_accum_time >= 0.5f) {
    state.smoothed_fps = static_cast<f32>(state.fps_accum_frames) / state.fps_accum_time;
    const auto &preset = kLightingPresets[state.active_lighting_preset % kLightingPresetCount];
    char title[256];
    std::snprintf(title, sizeof(title),
                  "Mosaic Foundry & Sky Courtyard | %.0f FPS | %s | AA:%s | "
                  "TESS:%s POM:%s | %s",
                  state.smoothed_fps, preset.name, AntiAliasingLabel(state.aa_mode),
                  state.tessellation_enabled ? "ON" : "OFF", state.parallax_enabled ? "ON" : "OFF",
                  cursor_locked ? "ESC Unlock" : "Click to Lock");
    mosaic::window::SetTitle(host.GetWindow(), title);
    state.fps_accum_time = 0.0f;
    state.fps_accum_frames = 0u;
  }
}

} /* namespace tps_sample */
