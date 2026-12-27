#include "fps_state.hpp"
#include "../../common/procedural_surface_maps.hpp"

namespace fps_sample {

std::string ResolveContentDir(const char *argv0, std::string_view subdir) {
  auto probe = [](const std::filesystem::path &candidate) -> bool {
    std::error_code ec;
    /* A pack is a directory or a .zip file. */
    return !candidate.empty() && std::filesystem::exists(candidate, ec) && !ec;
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
      if (exe_path.parent_path().has_parent_path()) {
        const std::filesystem::path exe_parent_rel =
            exe_path.parent_path().parent_path() / "content" / subdir;
        if (probe(exe_parent_rel)) {
          return std::string(mosaic::PathArg(exe_parent_rel).Utf8());
        }
      }
    }
  }
  const std::filesystem::path rel_bin = std::filesystem::path("bin") / "content" / subdir;
  if (probe(rel_bin)) {
    return std::string(mosaic::PathArg(rel_bin).Utf8());
  }
  return std::string(mosaic::PathArg(rel_cwd).Utf8());
}

void DrawHudHitmarker(mosaic::gfx::HudRenderer &hud, f32 cx, f32 cy, f32 size,
                      const glm::vec4 &col) {
  const f32 t = 2.0f;
  for (int i = 0; i < 4; ++i) {
    const f32 d = 4.0f + static_cast<f32>(i) * (size * 0.25f);
    hud.DrawRect(cx - d - t * 0.5f, cy - d - t * 0.5f, t, t, col);
    hud.DrawRect(cx + d - t * 0.5f, cy - d - t * 0.5f, t, t, col);
    hud.DrawRect(cx - d - t * 0.5f, cy + d - t * 0.5f, t, t, col);
    hud.DrawRect(cx + d - t * 0.5f, cy + d - t * 0.5f, t, t, col);
  }
}

mosaic::ecs::Entity SpawnStaticBox(mosaic::ecs::World &world, const glm::vec3 &pos,
                                   const glm::vec3 &size, const glm::quat &rot,
                                   const glm::vec4 &color, f32 grid_scale) {
  const auto e = world.Create();
  auto &tr = mosaic::ecs::AddTransform(world, e);
  tr.position = pos;
  tr.rotation = rot;
  tr.scale = size;
  tr.dirty = true;

  auto &col = world.Add<mosaic::ecs::ColliderComponent>(e);
  col.shape = mosaic::ecs::ColliderShape::Box;
  col.half_extents = {0.5f, 0.5f, 0.5f};
  col.friction = 0.7f;
  col.restitution = 0.1f;

  auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(e);
  rb.motion_type = mosaic::ecs::MotionType::Static;

  world.Add<RenderVisual>(e, RenderVisual{
                                 .mesh = MeshKind::Box,
                                 .surface = MaterialSurface::Grid,
                                 .color = color,
                                 .grid_scale = grid_scale,
                                 .uv_scale = std::max(grid_scale, 1.0f),
                                 .normal_scale = 0.90f,
                                 .metallic = 0.06f,
                             });
  return e;
}

mosaic::ecs::Entity SpawnEnergyBarrier(mosaic::ecs::World &world, const glm::vec3 &pos,
                                       const glm::vec3 &size, const glm::quat &rot) {
  const auto e = world.Create();
  auto &tr = mosaic::ecs::AddTransform(world, e);
  tr.position = pos;
  tr.rotation = rot;
  tr.scale = size;
  tr.dirty = true;

  auto &col = world.Add<mosaic::ecs::ColliderComponent>(e);
  col.shape = mosaic::ecs::ColliderShape::Box;
  col.half_extents = {0.5f, 0.5f, 0.5f};
  col.friction = 0.2f;
  col.restitution = 0.4f;

  auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(e);
  rb.motion_type = mosaic::ecs::MotionType::Static;

  world.Add<RenderVisual>(e, RenderVisual{
                                 .mesh = MeshKind::Box,
                                 .surface = MaterialSurface::None,
                                 .color = {0.18f, 0.80f, 0.98f, 0.10f},
                                 .alpha = 0.28f,
                                 .metallic = 0.10f,
                                 .emissive_strength = 0.45f,
                                 .emissive_color = {0.18f, 0.86f, 1.0f},
                                 .blend_mode = mosaic::gfx::MaterialBlendMode::AlphaBlend,
                                 .double_sided = true,
                                 .casts_shadow = false,
                             });
  return e;
}

mosaic::ecs::Entity SpawnDynamicCrate(mosaic::ecs::World &world, const glm::vec3 &pos, f32 size,
                                      const glm::vec4 &color) {
  const auto e = world.Create();
  auto &tr = mosaic::ecs::AddTransform(world, e);
  tr.position = pos;
  tr.scale = {size, size, size};
  tr.dirty = true;

  auto &col = world.Add<mosaic::ecs::ColliderComponent>(e);
  col.shape = mosaic::ecs::ColliderShape::Box;
  col.half_extents = {0.5f, 0.5f, 0.5f};
  col.friction = 0.6f;
  col.restitution = 0.18f;

  auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(e);
  rb.motion_type = mosaic::ecs::MotionType::Dynamic;
  rb.mass = 4.0f;

  world.Add<RenderVisual>(e, RenderVisual{
                                 .mesh = MeshKind::Box,
                                 .surface = MaterialSurface::Panel,
                                 .color = color,
                                 .grid_scale = 2.0f,
                                 .uv_scale = 1.0f,
                                 .normal_scale = 1.0f,
                                 .metallic = 0.14f,
                                 .is_crate = true,
                             });
  return e;
}

void RegisterArenaPrefabs(mosaic::serialize::TypeRegistry &type_registry,
                          mosaic::scene::PrefabRegistry &prefab_registry, const TargetLook &look) {
  /* The physics module registers the collider and rigidbody it uses. */
  (void)type_registry.Register<RenderVisual>("render_visual", "Render Visual", "FPS Sample");

  /* Author a reusable target_pedestal subtree rooted at base y = 0.0 */
  mosaic::ecs::World author_world{};
  const auto root = author_world.Create();
  author_world.Add<mosaic::ecs::NameComponent>(root).Set("PedestalRoot");
  {
    auto &tr = mosaic::ecs::AddTransform(author_world, root);
    tr.position = {0.0f, 0.0f, 0.0f};
    tr.scale = {1.0f, 1.0f, 1.0f};
    tr.dirty = true;
  }

  const auto pedestal = author_world.Create();
  author_world.Add<mosaic::ecs::NameComponent>(pedestal).Set("Pedestal");
  {
    auto &tr = mosaic::ecs::AddTransform(author_world, pedestal);
    tr.position = {0.0f, 0.50f, 0.0f};
    tr.scale = {1.1f, 1.0f, 1.1f};
    tr.dirty = true;

    auto &col = author_world.Add<mosaic::ecs::ColliderComponent>(pedestal);
    col.shape = mosaic::ecs::ColliderShape::Box;
    col.half_extents = {0.5f, 0.5f, 0.5f};
    col.friction = 0.7f;
    col.restitution = 0.1f;

    auto &rb = author_world.Add<mosaic::ecs::RigidbodyComponent>(pedestal);
    rb.motion_type = mosaic::ecs::MotionType::Static;

    author_world.Add<RenderVisual>(pedestal, RenderVisual{
                                                 .mesh = MeshKind::Box,
                                                 .surface = MaterialSurface::Metal,
                                                 .color = {0.72f, 0.78f, 0.86f, 0.22f},
                                                 .uv_scale = 2.0f,
                                                 .normal_scale = 0.65f,
                                                 .metallic = 0.88f,
                                             });
  }

  const auto target = author_world.Create();
  author_world.Add<mosaic::ecs::NameComponent>(target).Set("Target");
  {
    auto &tr = mosaic::ecs::AddTransform(author_world, target);
    tr.position = {0.0f, 1.38f, 0.0f};
    tr.scale = glm::vec3(look.core_radius * 2.0f);
    tr.dirty = true;

    auto &col = author_world.Add<mosaic::ecs::ColliderComponent>(target);
    col.shape = mosaic::ecs::ColliderShape::Sphere;
    col.radius = 0.5f;
    col.friction = 0.5f;
    col.restitution = 0.25f;

    auto &rb = author_world.Add<mosaic::ecs::RigidbodyComponent>(target);
    rb.motion_type = mosaic::ecs::MotionType::Static;

    author_world.Add<RenderVisual>(target, RenderVisual{
                                               .mesh = MeshKind::Sphere,
                                               .surface = MaterialSurface::Panel,
                                               .color = {0.96f, 0.34f, 0.22f, 0.32f},
                                               .uv_scale = 1.5f,
                                               .normal_scale = 0.80f,
                                               .metallic = 0.25f,
                                               .emissive_strength = 1.6f,
                                               .emissive_color = look.core_emissive,
                                               .is_target = true,
                                           });
  }

  mosaic::world::SetParent(author_world, pedestal, root);
  mosaic::world::SetParent(author_world, target, root);
  if (auto asset = mosaic::scene::CreatePrefabFromSubtree(author_world, root, "target_pedestal",
                                                          type_registry);
      asset) {
    (void)prefab_registry.RegisterPrefab("target_pedestal", std::move(asset->document));
  }
}

BoostPadHandles SpawnBoostPad(mosaic::ecs::World &world, const glm::vec3 &pad_pos,
                              const glm::vec3 &sensor_pos) {
  BoostPadHandles out{};

  /* Low-profile glowing floor plate sitting flush on y = 0.0 */
  out.visual = world.Create();
  {
    auto &tr = mosaic::ecs::AddTransform(world, out.visual);
    tr.position = pad_pos;
    tr.scale = {2.4f, 0.10f, 2.4f};
    tr.dirty = true;

    world.Add<RenderVisual>(out.visual, RenderVisual{
                                            .mesh = MeshKind::Box,
                                            .surface = MaterialSurface::Metal,
                                            .color = {0.12f, 0.92f, 0.56f, 0.18f},
                                            .uv_scale = 2.0f,
                                            .normal_scale = 0.50f,
                                            .metallic = 0.55f,
                                            .emissive_strength = 2.4f,
                                            .emissive_color = {0.15f, 1.0f, 0.58f},
                                            .casts_shadow = false,
                                            .is_boost_pad = true,
                                        });
  }

  /* Invisible trigger sensor volume centered at y = 0.65 */
  out.trigger = world.Create();
  {
    auto &tr = mosaic::ecs::AddTransform(world, out.trigger);
    tr.position = sensor_pos;
    tr.scale = {2.4f, 1.20f, 2.4f};
    tr.dirty = true;

    auto &col = world.Add<mosaic::ecs::ColliderComponent>(out.trigger);
    col.shape = mosaic::ecs::ColliderShape::Box;
    col.half_extents = {0.5f, 0.5f, 0.5f};
    col.is_trigger = true;

    auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(out.trigger);
    rb.motion_type = mosaic::ecs::MotionType::Static;
    rb.is_sensor = true;
  }

  return out;
}

mosaic::ecs::Entity SpawnSentinelBot(mosaic::ecs::World &world,
                                     const std::array<glm::vec3, 3> &waypoints, f32 hover_offset,
                                     const std::shared_ptr<mosaic::ai::BehaviorTree> &tree) {
  const auto e = world.Create();
  auto &tr = mosaic::ecs::AddTransform(world, e);
  tr.position = waypoints[0];
  tr.scale = {0.72f, 0.72f, 0.72f};
  tr.dirty = true;

  auto &col = world.Add<mosaic::ecs::ColliderComponent>(e);
  col.shape = mosaic::ecs::ColliderShape::Sphere;
  col.radius = 0.5f;
  col.friction = 0.3f;
  col.restitution = 0.2f;

  auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(e);
  rb.motion_type = mosaic::ecs::MotionType::Kinematic;

  auto &agent = world.Add<mosaic::ai::CrowdAgentComponent>(e);
  agent.radius = 0.55f;
  agent.neighbor_radius = 4.0f;
  agent.avoidance_weight = 1.35f;
  agent.group_mask = 1u;
  agent.active = true;

  auto &perc = world.Add<mosaic::ai::PerceptionComponent>(e);
  perc.sight_range = 16.0f;
  perc.sight_half_angle_rad = glm::radians(55.0f);
  perc.hearing_range = 6.0f;
  perc.team_id = 1u;
  perc.target_team_mask = 1u << 0u;
  perc.memory_duration = 5.0f;

  world.Add<SentinelBotComponent>(e, SentinelBotComponent{
                                         .waypoints = waypoints,
                                         .current_waypoint = 1u,
                                         .spawn_pos = waypoints[0],
                                         .scatter_timer = 0.0f,
                                         .scatter_dir = {0.0f, 0.0f, 0.0f},
                                         .hover_phase = hover_offset,
                                         .alerted = false,
                                     });
  world.Add<mosaic::ai::NavMeshAgentComponent>(e).arrive_radius = 0.3f;
  world.Add<mosaic::ai::BehaviorTreeComponent>(e).tree = tree;

  world.Add<RenderVisual>(e, RenderVisual{
                                 .mesh = MeshKind::Sphere,
                                 .surface = MaterialSurface::Metal,
                                 .color = {0.14f, 0.88f, 0.96f, 0.16f},
                                 .uv_scale = 2.0f,
                                 .normal_scale = 0.55f,
                                 .metallic = 0.72f,
                                 .emissive_strength = 2.4f,
                                 .emissive_color = {0.10f, 0.92f, 1.0f},
                                 .is_sentinel = true,
                             });
  return e;
}

ArenaHandles SpawnArenaAndPlayer(mosaic::ecs::World &world,
                                 const mosaic::serialize::TypeRegistry &type_registry,
                                 const mosaic::scene::PrefabRegistry &prefab_registry,
                                 u32 sentinel_count,
                                 const std::shared_ptr<mosaic::ai::BehaviorTree> &tree) {
  ArenaHandles out{};

  /* Player with Jolt CharacterControllerComponent (unit scale) */
  out.player = world.Create();
  {
    auto &tr = mosaic::ecs::AddTransform(world, out.player);
    tr.position = kPlayerSpawnPos;
    tr.scale = {1.0f, 1.0f, 1.0f};
    tr.dirty = true;

    auto &cc = world.Add<mosaic::ecs::CharacterControllerComponent>(out.player);
    cc.radius = 0.35f;
    cc.half_height = 0.55f;
    cc.max_slope = glm::radians(50.0f);
    cc.step_height = 0.45f;
    cc.gravity_factor = 1.0f;
    cc.layer = 1;

    auto &pt = world.Add<mosaic::ai::PerceptionTargetComponent>(out.player);
    pt.team_id = 0u;
    pt.noise_radius = 0.0f;
    pt.detectable = true;
  }

  /* 36m x 36m arena floor with top surface flush at y = 0.0 */
  const glm::quat ident{1.0f, 0.0f, 0.0f, 0.0f};
  (void)SpawnStaticBox(world, {0.0f, -0.25f, 0.0f}, {36.0f, 0.5f, 36.0f}, ident,
                       {0.34f, 0.37f, 0.42f, 0.82f}, 18.0f);

  /* Perimeter walls sitting flush on y = 0.0 */
  const glm::vec4 wall_col{0.28f, 0.31f, 0.36f, 0.86f};
  (void)SpawnStaticBox(world, {0.0f, 2.25f, -18.0f}, {36.6f, 4.5f, 0.6f}, ident, wall_col, 9.0f);
  (void)SpawnStaticBox(world, {0.0f, 2.25f, 18.0f}, {36.6f, 4.5f, 0.6f}, ident, wall_col, 9.0f);
  (void)SpawnStaticBox(world, {-18.0f, 2.25f, 0.0f}, {0.6f, 4.5f, 36.0f}, ident, wall_col, 9.0f);
  (void)SpawnStaticBox(world, {18.0f, 2.25f, 0.0f}, {0.6f, 4.5f, 36.0f}, ident, wall_col, 9.0f);

  /* Left stepped staircase (-10.5) leading flush to elevated overlook (y = 1.80) */
  const glm::vec4 stair_col{0.38f, 0.43f, 0.50f, 0.74f};
  const glm::vec4 deck_col{0.32f, 0.38f, 0.46f, 0.74f};
  for (int i = 0; i < 5; ++i) {
    const f32 step_h = 0.30f * static_cast<f32>(i + 1);
    const f32 z_pos = 2.15f - static_cast<f32>(i) * 0.70f;
    (void)SpawnStaticBox(world, {-10.5f, step_h * 0.5f, z_pos}, {3.6f, step_h, 0.70f}, ident,
                         stair_col, 2.0f);
  }
  (void)SpawnStaticBox(world, {-10.5f, kDeckHeight * 0.5f, -4.5f}, {4.4f, kDeckHeight, 7.0f}, ident,
                       deck_col, 4.0f);

  /* Translucent cyan energy railing along the inner edge of the left overlook */
  (void)SpawnEnergyBarrier(world, {-8.35f, kDeckHeight + 0.55f, -4.5f}, {0.08f, 1.10f, 6.6f},
                           ident);

  /* Right smooth sloped ramp (+10.5) joined flush to the right firing deck */
  {
    const f32 z_top = -1.0f;
    const f32 z_bot = 3.80f;
    const f32 dz = z_bot - z_top;
    const f32 dy = kDeckHeight;
    const f32 ramp_thick = 0.24f;
    const f32 half_thick = ramp_thick * 0.5f;
    const f32 slope_rad = std::atan2(dy, dz);
    const f32 ramp_len = std::sqrt(dz * dz + dy * dy);
    const f32 mid_y = dy * 0.5f;
    const f32 mid_z = (z_top + z_bot) * 0.5f;
    const f32 center_y = mid_y - half_thick * std::cos(slope_rad);
    const f32 center_z = mid_z - half_thick * std::sin(slope_rad);
    const glm::quat ramp_rot = glm::angleAxis(slope_rad, glm::vec3(1.0f, 0.0f, 0.0f));
    (void)SpawnStaticBox(world, {10.5f, center_y, center_z}, {3.6f, ramp_thick, ramp_len}, ramp_rot,
                         stair_col, 4.0f);
  }
  (void)SpawnStaticBox(world, {10.5f, kDeckHeight * 0.5f, -4.5f}, {4.4f, kDeckHeight, 7.0f}, ident,
                       deck_col, 4.0f);

  /* Clean low cover blocks in mid-arena with translucent energy shields on top */
  const glm::vec4 cover_col{0.26f, 0.33f, 0.42f, 0.62f};
  (void)SpawnStaticBox(world, {-4.5f, 0.60f, 4.0f}, {1.8f, 1.20f, 1.2f}, ident, cover_col, 2.0f);
  (void)SpawnEnergyBarrier(world, {-4.5f, 1.65f, 4.0f}, {1.76f, 0.90f, 0.08f}, ident);

  (void)SpawnStaticBox(world, {4.5f, 0.60f, 4.0f}, {1.8f, 1.20f, 1.2f}, ident, cover_col, 2.0f);
  (void)SpawnEnergyBarrier(world, {4.5f, 1.65f, 4.0f}, {1.76f, 0.90f, 0.08f}, ident);

  /* Polished metallic pedestal and glowing emissive energy beacon (far north) */
  {
    const auto ped = world.Create();
    auto &ptr = mosaic::ecs::AddTransform(world, ped);
    ptr.position = {0.0f, 0.70f, -15.2f};
    ptr.scale = {1.5f, 1.4f, 1.5f};
    ptr.dirty = true;

    auto &pcol = world.Add<mosaic::ecs::ColliderComponent>(ped);
    pcol.shape = mosaic::ecs::ColliderShape::Box;
    pcol.half_extents = {0.5f, 0.5f, 0.5f};
    auto &prb = world.Add<mosaic::ecs::RigidbodyComponent>(ped);
    prb.motion_type = mosaic::ecs::MotionType::Static;

    world.Add<RenderVisual>(ped, RenderVisual{
                                     .mesh = MeshKind::Box,
                                     .surface = MaterialSurface::Metal,
                                     .color = {0.82f, 0.86f, 0.92f, 0.14f},
                                     .uv_scale = 2.0f,
                                     .normal_scale = 0.60f,
                                     .metallic = 0.94f,
                                 });

    out.beacon = world.Create();
    auto &btr = mosaic::ecs::AddTransform(world, out.beacon);
    btr.position = {0.0f, 2.25f, -15.2f};
    btr.scale = {0.90f, 0.90f, 0.90f};
    btr.dirty = true;

    world.Add<RenderVisual>(out.beacon, RenderVisual{
                                            .mesh = MeshKind::Sphere,
                                            .surface = MaterialSurface::Metal,
                                            .color = {0.22f, 0.90f, 1.0f, 0.12f},
                                            .uv_scale = 2.0f,
                                            .normal_scale = 0.45f,
                                            .metallic = 0.35f,
                                            .emissive_strength = 3.2f,
                                            .emissive_color = {0.25f, 0.92f, 1.0f},
                                            .casts_shadow = false,
                                            .is_beacon = true,
                                        });
  }

  /* Neatly stacked dynamic crate pyramids with 0.02m vertical settling clearance */
  constexpr f32 kCrateSize = 0.88f;
  constexpr f32 kGap = 0.94f;
  const glm::vec4 crate_a{0.85f, 0.44f, 0.18f, 0.52f};
  const glm::vec4 crate_b{0.24f, 0.64f, 0.84f, 0.52f};
  const glm::vec4 crate_c{0.82f, 0.70f, 0.22f, 0.52f};

  /* Center-back pyramid resting flush on y = 0.0 */
  for (int row = 0; row < 4; ++row) {
    const int count = 4 - row;
    const f32 y = kCrateSize * 0.5f + static_cast<f32>(row) * (kCrateSize + 0.02f);
    for (int col = 0; col < count; ++col) {
      const f32 x = (static_cast<f32>(col) - static_cast<f32>(count - 1) * 0.5f) * kGap;
      const glm::vec4 c = ((row + col) % 2 == 0) ? crate_a : crate_b;
      (void)SpawnDynamicCrate(world, {x, y, -5.5f}, kCrateSize, c);
    }
  }

  /* Right firing deck pyramid resting flush on y = 1.80 */
  for (int row = 0; row < 3; ++row) {
    const int count = 3 - row;
    const f32 y = kDeckHeight + kCrateSize * 0.5f + static_cast<f32>(row) * (kCrateSize + 0.02f);
    for (int col = 0; col < count; ++col) {
      const f32 x = 10.5f + (static_cast<f32>(col) - static_cast<f32>(count - 1) * 0.5f) * kGap;
      (void)SpawnDynamicCrate(world, {x, y, -3.0f}, kCrateSize, crate_c);
    }
  }

  /* Left overlook pyramid resting flush on y = 1.80 */
  for (int row = 0; row < 2; ++row) {
    const int count = 2 - row;
    const f32 y = kDeckHeight + kCrateSize * 0.5f + static_cast<f32>(row) * (kCrateSize + 0.02f);
    for (int col = 0; col < count; ++col) {
      const f32 x = -10.5f + (static_cast<f32>(col) - static_cast<f32>(count - 1) * 0.5f) * kGap;
      (void)SpawnDynamicCrate(world, {x, y, -3.0f}, kCrateSize, crate_b);
    }
  }

  /* Flush low-profile boost pad + centered invisible trigger sensor */
  const BoostPadHandles pad = SpawnBoostPad(world, kBoostPadPos, kBoostSensorPos);
  out.boost_pad = pad.trigger;
  out.boost_pad_visual = pad.visual;

  /* 3 target_pedestal prefab instances on clean open sightlines */
  const std::array<glm::vec3, 3> pedestal_positions = {{
      {-10.5f, kDeckHeight, -6.5f},
      {10.5f, kDeckHeight, -6.5f},
      {0.0f, 0.0f, -11.5f},
  }};
  for (std::size_t i = 0u; i < pedestal_positions.size(); ++i) {
    mosaic::scene::PrefabInstanceOptions opts{};
    opts.override_position = true;
    opts.position = pedestal_positions[i];
    opts.name_prefix = "Showcase_" + std::to_string(i + 1u) + "_";
    if (auto inst = mosaic::scene::InstantiatePrefab(world, "target_pedestal", prefab_registry,
                                                     type_registry, opts);
        inst) {
      ++out.prefab_instances;
    }
  }

  /* Autonomous AI patrol/chase sentinel squad (6 drones on non-colliding loops) */
  const std::array<std::array<glm::vec3, 3>, kMaxSentinels> sentinel_routes = {{
      {{{-15.2f, kSentinelHeight, -14.0f},
        {-6.0f, kSentinelHeight, -14.0f},
        {-15.2f, kSentinelHeight, -9.8f}}},
      {{{15.2f, kSentinelHeight, -14.0f},
        {6.0f, kSentinelHeight, -14.0f},
        {15.2f, kSentinelHeight, -9.8f}}},
      {{{-15.2f, kSentinelHeight, 13.5f},
        {-8.0f, kSentinelHeight, 10.0f},
        {-15.2f, kSentinelHeight, 5.5f}}},
      {{{15.2f, kSentinelHeight, 13.5f},
        {8.0f, kSentinelHeight, 10.0f},
        {15.2f, kSentinelHeight, 5.5f}}},
      {{{-5.8f, kSentinelHeight, -1.2f},
        {5.8f, kSentinelHeight, -1.2f},
        {0.0f, kSentinelHeight, 0.8f}}},
      {{{-5.8f, kSentinelHeight, -8.8f},
        {5.8f, kSentinelHeight, -8.8f},
        {0.0f, kSentinelHeight, -7.8f}}},
  }};
  for (u32 i = 0u; i < std::min(sentinel_count, kMaxSentinels); ++i) {
    (void)SpawnSentinelBot(world, sentinel_routes[i], static_cast<f32>(i) * 1.05f, tree);
  }

  return out;
}

const char *AaModeName(mosaic::gfx_3d::AntiAliasingMode mode) noexcept {
  switch (mode) {
  case mosaic::gfx_3d::AntiAliasingMode::Taa:
    return "TAA";
  case mosaic::gfx_3d::AntiAliasingMode::Msaa4x:
    return "MSAA4x";
  case mosaic::gfx_3d::AntiAliasingMode::Fxaa:
    return "FXAA";
  case mosaic::gfx_3d::AntiAliasingMode::None:
    return "OFF";
  }
  return "TAA";
}

mosaic::gfx_3d::AntiAliasingMode CycleAaMode(mosaic::gfx_3d::AntiAliasingMode mode) noexcept {
  switch (mode) {
  case mosaic::gfx_3d::AntiAliasingMode::Taa:
    return mosaic::gfx_3d::AntiAliasingMode::Msaa4x;
  case mosaic::gfx_3d::AntiAliasingMode::Msaa4x:
    return mosaic::gfx_3d::AntiAliasingMode::Fxaa;
  case mosaic::gfx_3d::AntiAliasingMode::Fxaa:
    return mosaic::gfx_3d::AntiAliasingMode::None;
  case mosaic::gfx_3d::AntiAliasingMode::None:
    return mosaic::gfx_3d::AntiAliasingMode::Taa;
  }
  return mosaic::gfx_3d::AntiAliasingMode::Taa;
}

f32 CycleSharpenStrength(f32 current) noexcept {
  if (current < 0.15f) {
    return 0.30f;
  }
  if (current < 0.45f) {
    return 0.60f;
  }
  if (current < 0.75f) {
    return 0.90f;
  }
  return 0.0f;
}

mosaic::VoidResult FpsSampleState::OnInit(mosaic::RuntimeHost &host) {
  renderdoc = mosaic::rhi::RenderDocHook::TryAttach();

  auto &app = host.GetApp();
  MOSAIC_TRY(app.Provide(&assets));
  MOSAIC_TRY(app.Provide(&type_registry));
  MOSAIC_TRY(app.Provide(&ecs_runtime));
  MOSAIC_TRY(ecs_runtime.AttachTo(app));
  MOSAIC_TRY(app.EmplaceResource<mosaic::physics::PhysicsConfig>(
      mosaic::physics::PhysicsConfig{.max_bodies = 2048u}));
  const std::array<mosaic::ModuleDesc, 4> modules = {
      mosaic::input::MakeInputModuleDesc(),
      mosaic::physics::MakePhysicsModuleDesc(),
      mosaic::audio::MakeAudioModuleDesc(),
      mosaic::ai::MakeAiModuleDesc(),
  };
  MOSAIC_TRY(module_manager.ActivateModules(app, modules));
  MOSAIC_TRY(RegisterSentinelSystems(ecs_runtime));
  actions = app.Query<mosaic::input::ActionMap>();
  physics_scene = app.Query<mosaic::physics::Scene>();
  audio_runtime = app.Query<mosaic::audio::Runtime>();

  /* Register App-owned FrameStats resource (no global stats singleton). */
  if (auto fs = app.EmplaceResource<mosaic::stats::FrameStats>(); fs) {
    frame_stats = *fs;
  }

  auto dev_res = mosaic::rhi::RhiDevice::Create({.presentation_window = host.GetWindow(),
                                                 .validation = true,
                                                 .app_name = host.Config().title});
  if (!dev_res) {
    return std::unexpected(dev_res.error());
  }
  rhi = std::move(*dev_res);
  auto &dev = *rhi;
  tessellation_supported = dev.GetCaps().tessellation_shader;
  tessellation_enabled = tessellation_supported;

  /* Mount engine and sample packs via Pack #0 MountPackSet. */
  const std::string engine_dir = ResolveContentDir(argv0, "engine");
  const std::string sample_dir = ResolveContentDir(argv0, "fps_sample");
  std::vector<std::string> mod_dirs;
  for (const std::string &mod : mods) {
    /* A .zip may also be given by its path. */
    std::error_code ec;
    mod_dirs.push_back(mod.ends_with(".zip") && std::filesystem::exists(mod, ec)
                           ? std::string(mosaic::PathArg(std::filesystem::path(mod)).Utf8())
                           : ResolveContentDir(argv0, "mods/" + mod));
  }
  std::vector<std::string_view> pack_paths = {engine_dir, sample_dir};
  pack_paths.insert(pack_paths.end(), mod_dirs.begin(), mod_dirs.end());
  if (auto r = assets.MountPackSet(pack_paths); !r) {
    return std::unexpected(r.error());
  }
  MOSAIC_TRY_ASSIGN(config, LoadArenaConfig(assets));
  MOSAIC_TRY_ASSIGN(const TargetLook target_look, LoadTargetLook(assets));
  if (const auto found = assets.Exists(kAmbiencePath); found && *found) {
    has_ambience = true;
  } else {
    std::fprintf(stderr, "[FPS] %s is missing; playing without ambience.\n", kAmbiencePath);
  }
  sentinel_tree = MakeSentinelBehaviorTree({.patrol_speed = config.patrol_speed,
                                            .chase_speed = config.chase_speed,
                                            .standoff = config.standoff});

  /* Initialize RenderContext + composable opt-in passes. */
  const u32 init_w = host.FrameState().window_width;
  const u32 init_h = host.FrameState().window_height;
  if (auto r = render_ctx.Initialize(dev, {.width = init_w,
                                           .height = init_h,
                                           .vsync = true,
                                           .enable_gpu_profiler = !screenshot.Requested()});
      !r) {
    return std::unexpected(r.error());
  }
  if (auto up_res = mosaic::gfx::StagingUploader::Create(dev); up_res) {
    uploader = std::move(*up_res);
  } else {
    return std::unexpected(up_res.error());
  }
  MOSAIC_TRY_ASSIGN(
      pipeline, mosaic::gfx_3d::Forward3DPipeline::Create(dev, assets,
                                                          {.enable_water = true,
                                                           .enable_decals = true,
                                                           .enable_outlines = true,
                                                           .enable_particles_3d = true,
                                                           .csm_resolution = kCascadeShadowRes}));

  /* Upload procedural meshes */
  auto box_res = gpu_scene.UploadMesh(dev, mosaic::assets::MakeBoxMesh());
  auto sphere_res = gpu_scene.UploadMesh(dev, mosaic::assets::MakeSphereMesh());
  if (!box_res || !sphere_res) {
    return std::unexpected(mosaic::Error{mosaic::ErrorCategory::DeviceFailure,
                                         "Failed to upload procedural box/sphere meshes."});
  }
  box_mesh = *box_res;
  sphere_mesh = *sphere_res;

  /* Upload procedural bindless PBR texture sets + procedural sky IBL */
  if (auto samp_res = mosaic::gfx::CreateLinearRepeatSampler(dev, 8.0f); samp_res) {
    pbr_sampler = *samp_res;
    if (auto slot_res = dev.GetBindlessIndex(pbr_sampler, mosaic::rhi::DescriptorTable::Sampler);
        slot_res) {
      pbr_sampler_slot = *slot_res;
    }
  }
  if (auto upload_enc_res = dev.BeginCommands(mosaic::rhi::QueueType::Graphics); upload_enc_res) {
    auto upload_enc = std::move(*upload_enc_res);

    auto upload_pbr_set =
        [&](const mosaic::sample_assets::ProceduralPbrMaps &maps) -> PbrTextureSet {
      PbrTextureSet set{};
      if (auto r = mosaic::gfx::UploadTexture2D(dev, uploader, upload_enc, maps.width, maps.height,
                                                maps.albedo_rgba8,
                                                mosaic::rhi::Format::R8G8B8A8_UNORM_SRGB, true);
          r) {
        set.albedo = *r;
      }
      if (auto r = mosaic::gfx::UploadTexture2D(dev, uploader, upload_enc, maps.width, maps.height,
                                                maps.normal_rgba8,
                                                mosaic::rhi::Format::R8G8B8A8_UNORM, true);
          r) {
        set.normal = *r;
      }
      if (auto r = mosaic::gfx::UploadTexture2D(dev, uploader, upload_enc, maps.width, maps.height,
                                                maps.orm_rgba8, mosaic::rhi::Format::R8G8B8A8_UNORM,
                                                true);
          r) {
        set.orm = *r;
      }
      return set;
    };

    grid_tex_set =
        upload_pbr_set(mosaic::sample_assets::GenerateGridSurfacePbrMaps(kPbrTextureSize));
    panel_tex_set =
        upload_pbr_set(mosaic::sample_assets::GeneratePanelSurfacePbrMaps(kPbrTextureSize));
    metal_tex_set =
        upload_pbr_set(mosaic::sample_assets::GenerateBrushedMetalPbrMaps(kPbrTextureSize));
    /* Cooked by the build from textures/crate_albedo.png. */
    MOSAIC_TRY_ASSIGN(crate_albedo, mosaic::gfx::LoadTexture2D(dev, uploader, upload_enc, assets,
                                                               "textures/crate_albedo.ktx2"));

    if (auto ibl_res = mosaic::gfx::GenerateProceduralSkyIbl(dev, uploader, upload_enc, {});
        ibl_res) {
      procedural_ibl = *ibl_res;
      has_procedural_ibl = true;
    }

    if (auto pt = uploader.Submit(dev, std::move(upload_enc)); pt) {
      (void)dev.Wait(*pt);
      uploader.Reclaim(dev);
    }
  }

  /* Viewmodel materials */
  vm_receiver_mat = CreateViewmodelMaterial({0.20f, 0.22f, 0.26f}, 0.32f, 0.85f, 0.0f, true);
  vm_shroud_mat = CreateViewmodelMaterial({0.34f, 0.38f, 0.44f}, 0.26f, 0.85f, 0.0f, true);
  vm_rail_mat = CreateViewmodelMaterial({0.12f, 0.13f, 0.16f}, 0.40f, 0.85f, 0.0f, true);
  vm_core_mat = CreateViewmodelMaterial({0.15f, 0.88f, 1.0f}, 0.20f, 0.15f, 2.5f, false);
  vm_flash_mat = CreateViewmodelMaterial({1.0f, 0.82f, 0.25f}, 0.20f, 0.0f, 2.5f, false);

  jump_action_id = actions->RegisterAction("jump");
  actions->BindKey(jump_action_id, mosaic::input::Keys::Space);
  RegisterArenaPrefabs(type_registry, prefab_registry, target_look);

  auto &world = ecs_runtime.GetWorld();
  const ArenaHandles handles = SpawnArenaAndPlayer(world, type_registry, prefab_registry,
                                                   config.sentinel_count, sentinel_tree);
  player_entity = handles.player;
  beacon_entity = handles.beacon;
  boost_pad_entity = handles.boost_pad;
  boost_pad_visual_entity = handles.boost_pad_visual;
  prefab_instance_count = handles.prefab_instances;
  mosaic::world::UpdateTransforms(world, 0u, true);
  /* The static arena is the same after every reset, so one bake serves the whole run. */
  MOSAIC_TRY_ASSIGN(mosaic::ai::TiledNavMesh navmesh, BuildArenaNavMesh(world));
  MOSAIC_TRY(app.EmplaceResource<mosaic::ai::TiledNavMesh>(std::move(navmesh)));
  return {};
}

} /* namespace fps_sample */
