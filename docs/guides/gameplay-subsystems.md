# Gameplay Subsystems

Concise integration recipes for Mosaic's optional domain modules. Every module is gated by a `MOSAIC_ENABLE_*` CMake option and obeys strict reverse-order teardown.

**Axes and units.** Right-handed, `+X` right, `+Y` up, `-Z` forward. Every runtime angle is radians: `CameraComponent` yaw/pitch (zero looks along `-Z`, positive yaw turns left), light cone half-angles, `ColliderComponent::rotation_euler`, `CharacterControllerComponent::max_slope` and `LocomotionComponent` yaw. Physics scenes and saved state that used the older `rotation_euler_deg` / `max_slope_deg` fields migrate on load (component schema 2); an application that serializes `CameraComponent` itself must convert its saved yaw and pitch, as `radians(-(yaw_deg + 90))` and `radians(pitch_deg)`.

Imported rigs are a property of the model, not of the engine: glTF and Mixamo characters face `+Z`. Turn them when drawing (`yaw + pi`), put the same turn into `SkeletonComponent::mesh_to_entity` so that foot placement and ragdolls find the mesh, and give look-at solvers the joint's own forward axis (`animation::kImportedRigForward`, the `LookAt` node default).

## Turning a module on

A domain module can be driven by hand, as below, or activated so that the host creates, steps and tears it down. `examples/fps_sample/src/fps_arena.cpp` activates input, physics, audio and AI this way, after providing the services they use (`Assets`, the type registry, the `EcsRuntime`):

```cpp
mosaic::ModuleManager modules; /* <mosaic/modules/module.hpp> */
const std::array<mosaic::ModuleDesc, 2> wanted = {
    mosaic::physics::MakePhysicsModuleDesc(), /* <mosaic/physics/module.hpp> */
    mosaic::audio::MakeAudioModuleDesc(),     /* <mosaic/audio/module.hpp> */
};
MOSAIC_TRY(modules.ActivateModules(app, wanted));
/* ... */
MOSAIC_TRY(modules.DeactivateAll(app)); /* reverse order */
```

Do one or the other for a subsystem, not both, or it is stepped twice.

## 1. Physics (`mosaic::physics` — Jolt Physics)

Headers: `<mosaic/physics/scene.hpp>`, `<mosaic/physics/components.hpp>`, `<mosaic/physics/physics_events.hpp>`, `<mosaic/physics/interpolation.hpp>`, `<mosaic/physics/physics_system.hpp>`, `<mosaic/physics/module.hpp>`.  
**Headless-safe:** Yes (zero graphics dependencies).

Activate `mosaic::physics::MakePhysicsModuleDesc()` to have the host create, step, and interpolate the scene. To drive it by hand:

```cpp
mosaic::physics::Scene physics;
MOSAIC_TRY(physics.Initialize({.max_bodies = 16384u, .num_threads = 0}));

/* Inside on_fixed_update (strict order): */
physics.BeginFixedStep(world);
physics.StepSimulation(world, static_cast<f32>(fixed_dt));
physics.UpdateCharacters(world, static_cast<f32>(fixed_dt));
physics.EndFixedStep(world);
/* Or call physics.StepFixed(world, dt, 1, deterministic) */

/* Queries: */
mosaic::physics::RayHit hit{};
if (physics.RayCast(origin, dir, 100.0f, hit, {.ignore_entity = player})) {
  /* Use hit.entity, hit.point, hit.normal, hit.distance */
}

/* Shutdown: */
physics.Shutdown();
```

A fixed step runs in this order:

```mermaid
flowchart LR
    A["BeginFixedStep: ECS to Jolt"] --> B["StepSimulation"] --> C["UpdateCharacters"] --> D["EndFixedStep: Jolt to ECS"]
```

### Recipe: drop a crate onto a floor

```cpp
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/physics/components.hpp>
#include <mosaic/physics/scene.hpp>

mosaic::VoidResult DropCrate() {
  mosaic::ecs::World world;

  const auto floor = world.Create();
  mosaic::ecs::AddTransform(world, floor).position = {0.0f, -0.5f, 0.0f};
  world.Add<mosaic::ecs::ColliderComponent>(floor).half_extents = {10.0f, 0.5f, 10.0f};
  world.Add<mosaic::ecs::RigidbodyComponent>(floor).motion_type = mosaic::ecs::MotionType::Static;

  const auto crate = world.Create();
  mosaic::ecs::AddTransform(world, crate).position = {0.0f, 5.0f, 0.0f};
  world.Add<mosaic::ecs::ColliderComponent>(crate).half_extents = {0.5f, 0.5f, 0.5f};
  world.Add<mosaic::ecs::RigidbodyComponent>(crate).motion_type = mosaic::ecs::MotionType::Dynamic;

  mosaic::physics::Scene physics;
  MOSAIC_TRY(physics.Initialize());

  const f32 dt = 1.0f / 60.0f;
  for (u32 step = 0u; step < 120u; ++step) {
    physics.BeginFixedStep(world);
    physics.StepSimulation(world, dt);
    physics.UpdateCharacters(world, dt);
    physics.EndFixedStep(world);
  }

  mosaic::physics::RayHit hit{};
  const bool found = physics.RayCast({0.0f, 10.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 100.0f, hit, {});
  static_cast<void>(found); /* hit.entity is the crate, resting on the floor */

  physics.Shutdown();
  return {};
}
```

- **Teleport trap:** Never write `TransformComponent::position` directly on a simulated body—`BeginFixedStep` reverts it. Always call `physics.Teleport(world, entity, pos, rot)`.
- **Events:** `ContactEvents()` and `TriggerEvents()` return spans valid until the next step or `ResetWorld()`. `ContactEvent::speed` is how fast the two bodies met, in m/s, at a `Begin` contact: use it for impact sounds and damage.

### Forces, damping and groups

- `AddImpulse` and `AddForce` push a body at its center of mass. `AddImpulseAt` and `AddForceAt` push it at a point in world space, such as `RayHit::point`, and so turn it too. An impulse acts once; a force acts for one step, so apply it again in every step.
- `SetGravity` changes the gravity of the scene, and `RigidbodyComponent::gravity_factor` that of one body. Characters use only its `y`. Bodies at rest feel a change when something wakes them.
- `RigidbodyComponent::linear_damping` and `angular_damping` slow a body down. A linear damping of 1 leaves 37 % of the speed after a second. They are read when the body is registered.
- Bodies with the same non-zero `ColliderComponent::collision_group` do not collide with each other, such as the parts of one machine. To separate whole kinds of bodies, use `layer` and `SetLayerCollision`.
- `CharacterControllerComponent::enabled = false` takes a character out of the simulation, for a vehicle seat or a cutscene, and leaves its entity where it is. Set to `true` again, the capsule starts at the pose that the entity has then.

### Joints

A `JointComponent` ties the body of its entity to `connected_entity`, or to the world when that is invalid.

| `JointType` | Leaves free | Limits |
|---|---|---|
| `Fixed` | nothing | - |
| `Point` | turning in every direction | - |
| `Distance` | everything within a distance of the other anchor | `min_limit`, `max_limit` in metres |
| `Hinge` | turning about `hinge_axis` | `min_limit`, `max_limit` in radians |
| `Slider` | moving along `hinge_axis` | `min_limit`, `max_limit` in metres |
| `SwingTwist` | swinging around `hinge_axis` and twisting about it, like a shoulder | `swing_limit` for the cone; `min_limit`, `max_limit` for the twist; all in radians |

`anchor_a` and `hinge_axis` are in the space of the joint's own body. `anchor_b` is in the space of the other body, or in world space without one. Limits count only with `enable_limits`.

**Sign:** angles and positions are those of the *connected* body, or of the world, as seen from the joint's own body. Positive values therefore move the owner the other way: a door that is to open by +1.2 rad gets the target -1.2 and needs a `min_limit` below it.

```cpp
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/physics/components.hpp>

/* A door of 1 m x 2 m that a motor opens and that a blast tears off. */
mosaic::ecs::Entity MakeDoor(mosaic::ecs::World &world) {
  const auto door = world.Create();
  mosaic::ecs::AddTransform(world, door).position = {0.5f, 1.0f, 0.0f};
  world.Add<mosaic::ecs::ColliderComponent>(door).half_extents = {0.5f, 1.0f, 0.05f};
  world.Add<mosaic::ecs::RigidbodyComponent>(door).mass = 20.0f;

  auto &hinge = world.Add<mosaic::ecs::JointComponent>(door);
  hinge.type = mosaic::ecs::JointType::Hinge;
  hinge.anchor_a = {-0.5f, 0.0f, 0.0f}; /* the edge of the door */
  hinge.anchor_b = {0.0f, 1.0f, 0.0f};  /* the same point in the world */
  hinge.hinge_axis = {0.0f, 1.0f, 0.0f};
  hinge.enable_limits = true;
  hinge.min_limit = -1.6f;
  hinge.max_limit = 0.0f;
  hinge.friction = 2.0f;       /* N m, while the motor is off */
  hinge.break_force = 8000.0f; /* N */
  return door;
}

void OpenDoor(mosaic::ecs::World &world, mosaic::ecs::Entity door) {
  auto &hinge = world.Get<mosaic::ecs::JointComponent>(door);
  hinge.motor = mosaic::ecs::JointMotor::Position;
  hinge.motor_target = -1.2f;
  hinge.motor_max_force = 200.0f; /* N m */
}
```

- **Motors** work for `Hinge`, `Slider` and `SwingTwist`. `Velocity` drives at `motor_target` per second. `Position` drives to `motor_target` like a damped spring, set by `motor_frequency` and `motor_damping`. A `SwingTwist` joint has only the `Position` motor, which drives to `motor_rotation`.
- `motor_max_force` is the most that a motor may push. One that is weaker than the load gives way.
- `friction` holds against the motion while the motor is off.
- `break_force` breaks the joint under a stronger pull and clears `enabled`. Set `enabled` again to mend it.
- Angles count from the pose in which the joint is made. With `use_rest_rotation` they count from `rest_rotation` instead, the rotation of the connected body in the space of the joint's own body. Zero must lie within the limits, except for `Distance`.
- Change the motor, `friction` and `break_force` whenever you like. Any other change makes the joint again, and without `use_rest_rotation` its angles then count from the present pose.

### What physics does not have

There are no vehicles, no cloth or other soft bodies, no buoyancy and no height-field colliders. A simple vehicle can be built from bodies and joints, buoyancy from `AddForceAt` in every step, and terrain from triangle meshes.

## 2. Spatial Audio (`mosaic::audio` — miniaudio)

Headers: `<mosaic/audio/audio_runtime.hpp>`, `<mosaic/audio/components.hpp>`, `<mosaic/audio/audio_settings.hpp>`, `<mosaic/audio/audio_system.hpp>`, `<mosaic/audio/module.hpp>`.  
**Headless-safe:** `Initialize()` returns a `DeviceFailure` error when no audio device exists, and the runtime stays usable in silent mode.

```cpp
mosaic::audio::Runtime audio;
if (audio.Initialize()) { /* VoidResult */
  audio.SetAssets(&assets);
  audio.SetBusVolume(mosaic::audio::AudioBus::SFX, 0.8f);
}

/* Per frame: */
audio.Update(world, cam_pos, cam_fwd, cam_up);
const mosaic::audio::VoiceHandle shot =
    audio.PlayOneShot3D({.asset_path = "assets/audio/shot.ogg", .position = muzzle_pos});
audio.SetVoiceOcclusion(shot, 0.7f); /* later, if a wall gets in the way */
audio.StopVoice(shot);

/* Shutdown BEFORE destroying `assets`: */
audio.SetAssets(nullptr);
audio.Shutdown();
```

The order that matters:

```mermaid
sequenceDiagram
    participant G as Game
    participant A as audio::Runtime
    participant S as Assets
    G->>A: Initialize
    G->>A: SetAssets(assets)
    loop every frame
        G->>A: Update(world, listener)
        G->>A: PlayOneShot3D(asset path)
        A->>S: read and decode on a worker
    end
    G->>A: SetAssets(nullptr), Shutdown
    Note over S: only now may Assets be destroyed
```

- **Lifetime invariant:** `SetAssets(&assets)` borrows `assets`; always call `SetAssets(nullptr)` (or `audio.Shutdown()`) before `assets` is destroyed.
- **One path namespace:** `AudioSourceComponent::path`, `PlayOneShot3D` and `PlayOneShot2D` all take virtual asset paths. Without a bound `Assets` store nothing plays.
- **Formats:** WAV, FLAC, MP3 and Ogg Vorbis.
- **Decoded or streamed:** by default a worker decodes the whole file into an LRU cache (`PreloadSoundAsync`, `SetAudioCacheBudgetBytes`). `stream = true`, and everything on the Music bus, is read in chunks while it plays. Loose files and stored (uncompressed) zip entries are read on demand; a deflated zip entry is inflated into memory when the stream opens and decoded from there, so store long music uncompressed.
- **Voice handles:** one-shots return a `VoiceHandle`. It goes stale when the voice finishes, is stopped or stolen (32 voices, lowest priority first), or the runtime shuts down; operations on a stale handle do nothing. A voice has no maximum lifetime.
- **Occlusion:** a value in [0, 1] on `AudioSourceComponent`, `OneShot3DDesc` or `SetVoiceOcclusion` low-passes the voice (20 kHz down to 800 Hz) and attenuates it to half. Provide a `SpatialOcclusion` resource to compute it from the world for spatial components; the larger value wins.
- **Without speakers:** `Initialize({.output = AudioOutput::Null})` uses a silent real-time device; `AudioOutput::Offline` opens none and lets the caller pull the mix with `Render`.

## 3. Input Action Mapping (`mosaic::input`)

Headers: `<mosaic/input/actions.hpp>`, `<mosaic/platform/input.hpp>`, `<mosaic/platform/gamepad.hpp>`, `<mosaic/input/module.hpp>`.

Game code asks about named actions ("Jump") and axes ("MoveX"). An `ActionMap` binds those names to keys, mouse and gamepads.

```cpp
#include <mosaic/input/actions.hpp>

struct PlayerInput {
  u32 jump = mosaic::input::kInvalidId;
  u32 move_x = mosaic::input::kInvalidId;
};

PlayerInput BindPlayerInput(mosaic::input::ActionMap &actions) {
  PlayerInput input{.jump = actions.RegisterAction("Jump"),
                    .move_x = actions.RegisterAxis("MoveX")};
  actions.BindKey(input.jump, mosaic::input::Keys::Space);
  actions.BindGamepadButton(input.jump, mosaic::input::GamepadButton::A);
  actions.BindAxisKeys(input.move_x, mosaic::input::Keys::D, mosaic::input::Keys::A);
  actions.BindGamepadAxis(input.move_x, mosaic::input::GamepadAxis::LeftX);
  return input;
}

void ReadPlayerInput(mosaic::input::ActionMap &actions, const PlayerInput &input) {
  if (actions.ConsumeBufferedAction(input.jump, 0.14f)) {
    /* pressed within the last 0.14 s: jump */
  }
  const f32 move = actions.AxisValue(input.move_x); /* -1 .. 1 */
  static_cast<void>(move);
}
```

With the input module active, the `ActionMap` is an `App` resource (`app.Query<mosaic::input::ActionMap>()`) and is updated in the `Input` stage of every frame. Without the module, call `mosaic::input::UpdateGamepads()` and `actions.UpdateActions(dt)` yourself once per frame, before you read it.

Under `RuntimeHost`, do not call `mosaic::input::Update()`. The host calls it before it polls events; calling it again in a frame loses key presses. A program with its own loop calls it once per frame, before polling.

`ActionPressed` is true for one frame. A frame can have no fixed step or several, so in `on_fixed_update` use `ConsumeBufferedAction`, which reports a press once.

- **Contexts:** actions and axes belong to a context. Only the global context and the top of the stack (`PushContext`, `PopContext`) are active.
- **Chords:** `BindKey(action, key, mosaic::input::KeyModifiers::Shift)`. While a chord is held, unmodified bindings of the same key are suppressed.
- **Rebinding screens:** `PollAnyPressedKey` and `PollAnyPressedGamepadButton` report the next press; `SetPrimaryKeyBinding` and `SetPrimaryAxisKeyBinding` replace the keys of an action or axis, and `ListActions` and `ListAxes` tell the current ones. `templates/mosaic-game` has a complete screen.
- **Sticks:** `ReadStick` and `ReadAxis` return values after a deadzone, set with `SetGamepadDeadzone`.

### Binding files

`SaveBindings(path)` and `LoadBindings(path)` write and read JSON at a file system path, for example under `mosaic::platform::fs::UserDataDir(app_name)`. Keys, buttons and axes are written by name, the names of the C++ enumerators:

```json
{
  "version": 1,
  "actions": [{"name": "Jump", "context": "",
               "keys": [{"key": "Space", "modifiers": ["Shift"]}],
               "mouse_buttons": [], "gamepad_buttons": ["A"]}],
  "axes": [{"name": "MoveX", "context": "",
            "keys": [{"positive": "D", "negative": "A"}],
            "gamepad_axes": [{"axis": "LeftX", "scale": 1.0}],
            "mouse_axes": [{"axis": "MouseDeltaX", "scale": 0.1, "invert": false}]}]
}
```

The whole file is checked before anything changes. Unknown members or names, scales outside [-1000, 1000] and more than 32 bindings in one list are errors that name the element, such as `actions[0].keys[0].key: unknown key 'Spce'`. `LoadBindings` replaces the bindings of the actions and axes in the file, so an action that a game update adds keeps its default; it reports `FileNotFound` when nothing was saved yet, and keeps the current bindings on any failure.

### Several gamepads

Up to `MAX_GAMEPADS` (4) controllers are read. By default a map reads all of them: a button on any pad counts, and each stick comes from the pad that deflects it furthest. For local multiplayer use one `ActionMap` per player and restrict each with `SetGamepad(slot)`; `kAnyGamepad` restores the default. The module provides and updates one map, so you own and update the others. Keyboard and mouse bindings are not per player: every map that binds a key sees it.

`GamepadConnected`, `PrimaryGamepad` and `GamepadRumble` are in `<mosaic/platform/gamepad.hpp>`.

### Capture for UI

While a menu or text field owns the input, capture it:

| Call | Effect |
|---|---|
| `mosaic::input::SetCaptureKeyboard(true)` | `IsKeyDown` and friends report nothing; actions do not see keys |
| `mosaic::input::SetCaptureMouse(true)` | Buttons and wheel report nothing. The mouse position stays readable; mouse delta is zero unless the cursor is locked |
| `mosaic::input::SetCaptureGamepad(true)` | Actions do not see gamepads. The raw `Gamepad*` functions keep reporting, so the UI can navigate with the pad |

The flags are global and stay set until you clear them. The UI can still read the keyboard and mouse buttons with `IsKeyHeldRaw` and `IsButtonHeldRaw`. Typed text is queued for `GetTextInput` (clear it with `ClearTextInput`).

## 4. Skeletal Animation & GPU Skinning (`mosaic::animation`, `mosaic::anim_gfx`)

Headers: `<mosaic/animation/anim_graph.hpp>`, `<mosaic/animation/locomotion.hpp>`, `<mosaic/animation/ik.hpp>`, `<mosaic/animation/inertialization.hpp>`, `<mosaic/animation/montage.hpp>`, `<mosaic/animation/root_motion.hpp>`, `<mosaic/animation/foot_placement.hpp>`, `<mosaic/animation/humanoid.hpp>`, `<mosaic/animation/components.hpp>`, `<mosaic/animation/module.hpp>`, `<mosaic/anim_physics/ragdoll.hpp>`, `<mosaic/anim_physics/ground.hpp>`, `<mosaic/anim_physics/module.hpp>`, `<mosaic/anim_gfx/gpu_skinning_runtime.hpp>`.

- **`mosaic::animation`** is **100% headless-safe** (pure math: poses, blend graphs, locomotion, inertialization, IK including TwoBone/FootIK/LookAt/FABRIK, root motion, montages, notifies).
- **`mosaic::anim_gfx`** is the isolated GPU bridge. `GpuSkinningPass` follows the pass contract: `AddToGraph` takes every `GpuSkinnedMesh` with its pose behind one barrier pair and returns the handles to pass as `Forward3DFrameInput::geometry_reads`. Each mesh cycles through a 4-buffer ring (`kSkinnedBuffers = kFramesInFlight + 1u`), so the buffer to draw from changes every frame. Call `GpuSkinnedMesh::RegisterWith(scene, submeshes, aabb_min, aabb_max)` once; `AddToGraph` then points its parts at the right buffer. After `AddToGraph`, `GpuSkinnedMesh::Submit(scene, object, material_of)` draws every part with correct motion vectors.
- **`mosaic::anim_physics`** joins animation and physics, also without graphics: the ground for foot placement, and ragdolls.
- Reference: `examples/tps_sample/src/tps_character.cpp`. There `X` switches the ragdoll on and off.

```mermaid
flowchart LR
    A["AnimGraphAsset"] -->|Compile| D["AnimGraphDef (shared)"]
    D --> C["AnimGraphContext (one per character)"] -->|Evaluate| P["pose"] --> G["anim_gfx skinning (optional)"]
```

### Recipe: blend idle, walk and run by speed

The skeleton and clips come from `LoadMesh` and `LoadAnimationClips` (see [Assets & Modding](assets-and-modding.md)); the clip names must match theirs.

```cpp
#include <vector>

#include <mosaic/animation/anim_graph.hpp>

mosaic::Result<mosaic::animation::AnimGraphDef> BuildLocomotionGraph() {
  using namespace mosaic::animation;
  AnimGraphAsset graph;
  graph.variables = {{.name = "speed", .type = VarType::Float}};
  graph.nodes.resize(2u);

  GraphNode &move = graph.nodes[0];
  move.kind = NodeKind::BlendSpace1D;
  move.x_var = "speed";
  move.samples_1d = {{"Idle", 0.0f}, {"Walk", 1.5f}, {"Run", 4.0f}};

  GraphNode &result = graph.nodes[1];
  result.kind = NodeKind::Result;
  result.inputs = {0u}; /* the pose of node 0 */
  graph.result_node = 1u;
  return Compile(graph);
}

void Animate(const mosaic::animation::AnimGraphDef &graph,
             mosaic::animation::AnimGraphContext &character,
             const mosaic::assets::SkeletonAsset &skeleton,
             const std::vector<mosaic::assets::AnimationClip> &clips, f32 speed, f32 dt) {
  character.SetFloat("speed", speed);
  mosaic::animation::Evaluate(graph, character, skeleton, clips, dt);
  /* character.output is the final local-space pose. */
}
```

Call `character.Init(graph)` once before setting variables.

### Feet on stairs and slopes

Clips are made for a flat floor. `FootPlacementComponent` moves each foot by the height of the ground below it, lowers the pelvis so that the lower leg reaches, turns the soles along the slope and keeps a standing foot from sliding. It works after the graph, the clip and the montages, on an entity that has a `SkeletonComponent` and an `AnimatorComponent`.

Activate `mosaic::anim_physics::MakeAnimPhysicsModuleDesc()` together with the physics and animation modules. It finds the ground in the physics scene. Then:

```cpp
#include <mosaic/animation/components.hpp>
#include <mosaic/animation/foot_placement.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/physics/components.hpp>

#include <glm/gtc/matrix_transform.hpp>

void PlaceFeet(mosaic::ecs::World &world, mosaic::ecs::Entity character) {
  /* The mesh faces +Z and is drawn turned by pi, with its origin at the entity's. */
  auto &skeleton = world.Get<mosaic::ecs::SkeletonComponent>(character);
  skeleton.mesh_to_entity =
      glm::rotate(glm::mat4(1.0f), glm::pi<f32>(), glm::vec3(0.0f, 1.0f, 0.0f));

  const f32 step = world.Get<mosaic::ecs::CharacterControllerComponent>(character).step_height;
  world.Add<mosaic::ecs::FootPlacementComponent>(character).reach = step;
}
```

- **The origin of the mesh is the floor.** The height of a foot is measured from there. When the entity is the middle of a capsule, or the mesh is turned or scaled as it is drawn, `mesh_to_entity` must say so. If it changes, as with a character that turns only its mesh, set it before each step.
- **Rigs:** hips, knees and feet are found by their joint names, as Mixamo, Unreal, VRM and Rigify write them. `animation::FindLegs` tells whether a skeleton has any; without legs, the pose stays as it is. Only two legs are placed.
- **In the air** nothing is changed: the ground query finds nothing while the `CharacterControllerComponent` is not `grounded`. Fade `weight` to 0 for climbing, swimming and sitting.
- **Ground of your own**, such as a height map: provide an `animation::GroundQuery` resource before `mosaic.anim_physics` is activated, which then keeps it. A game that calls `UpdateAnimation` itself passes the query as the last argument.
- **The `FootIK` node** of the graph is for the other cases: joints with other names, or feet whose targets the game computes itself, such as pedals and ladder rungs. It needs the joint names and a target for each foot. Do not use both for the same legs.

### Ragdolls

A `RagdollComponent` hands the joints of a character to physics. It needs the `mosaic.anim_physics` module and an entity with a `SkeletonComponent` and an `AnimatorComponent`.

```cpp
#include <mosaic/anim_physics/ragdoll.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/physics/scene.hpp>

/* The character falls, thrown by `push` in m/s. */
void KnockDown(mosaic::ecs::World &world, mosaic::ecs::Entity character, const glm::vec3 &push) {
  if (!world.Has<mosaic::ecs::RagdollComponent>(character))
    world.Add<mosaic::ecs::RagdollComponent>(character);
  auto &ragdoll = world.Get<mosaic::ecs::RagdollComponent>(character);
  ragdoll.launch_velocity = push;
  ragdoll.mode = mosaic::ecs::RagdollMode::Limp;
}

void StandUp(mosaic::ecs::World &world, mosaic::ecs::Entity character) {
  world.Get<mosaic::ecs::RagdollComponent>(character).mode = mosaic::ecs::RagdollMode::Off;
}

/* A shot at a part of a ragdoll pushes that part. Returns whose it is. */
mosaic::ecs::Entity ShootRagdoll(mosaic::ecs::World &world, mosaic::physics::Scene &scene,
                                 const mosaic::physics::RayHit &hit, const glm::vec3 &impulse) {
  const auto *part = world.TryGetConst<mosaic::ecs::RagdollPartComponent>(hit.entity);
  if (part == nullptr)
    return mosaic::ecs::InvalidEntity;
  scene.AddImpulseAt(world, hit.entity, impulse, hit.point);
  return part->owner;
}
```

- **`Limp`** falls as a lifeless body does. **`Powered`** also drives the joints to the animated pose, with `stiffness` and `strength`. It is for reactions and stumbling; nothing keeps such a body upright.
- The bodies start in the present pose with the present motion, plus `launch_velocity`, which is used once.
- While it is on, the character controller is switched off and the entity follows the pelvis along the ground, so that cameras and sounds stay with the body. Give the character no movement in that time.
- `Off` blends back to the animation in `blend_out` seconds. The engine does not choose a clip for getting up: play one from the game.
- The bodies are entities of their own, listed in `parts`, each with a `RagdollPartComponent` that names its owner and its bone. They do not collide with each other, so limbs can pass through the body.
- **Rigs:** `MakeHumanoidRagdoll` finds the parts of the body by the same joint names as foot placement. For another creature, or other limits, fill `bones` before the start. Without a pelvis or with bones that do not fit, a warning is logged, `failed` is set and the animation goes on.
- The mesh must be scaled evenly, and `mesh_to_entity` must match how it is drawn.
- `bones` and the pose are not saved. A ragdoll that was on in a saved world starts again from the animated pose.

## 5. AI & Navigation (`mosaic::ai`)

Headers: `<mosaic/ai/crowd_agent.hpp>`, `<mosaic/ai/tiled_navmesh.hpp>`, `<mosaic/ai/navigation.hpp>`, `<mosaic/ai/local_avoidance.hpp>`, `<mosaic/ai/behavior_tree.hpp>`, `<mosaic/ai/behavior_tree_system.hpp>`, `<mosaic/ai/module.hpp>`.

| Component | Maturity | Notes |
|---|---|---|
| `PerceptionSystem` & `CrowdAvoidanceSystem` (`crowd_agent.hpp`) | **Production** | Wired into both `fps_sample` and `tps_sample` |
| `TiledNavMesh` (Recast/Detour) | **Production** | Unit-tested (`test_ai_tiled_navmesh.cpp`); used by the `fps_sample` sentinels |
| `BehaviorTree` | **Production** | Unit-tested (`test_behavior_tree.cpp`); used by the `fps_sample` sentinels |

### Recipe: a behaviour tree

A `Selector` tries its children until one does not fail, a `Sequence` runs them until one does not succeed. Build the tree once and share it; each agent keeps its own `Blackboard`. `.Name("...")` names the node added last for tools, which can also list `Blackboard::Values()`.

```mermaid
flowchart TD
    S["Selector"] --> Q["Sequence"]
    S --> I["Action: idle"]
    Q --> C["Condition: target visible?"]
    Q --> A["Action: chase"]
```

```cpp
#include <mosaic/ai/behavior_tree.hpp>

mosaic::ai::BehaviorTree BuildGuardTree() {
  using mosaic::ai::BtContext;
  using mosaic::ai::BtStatus;

  mosaic::ai::BehaviorTreeBuilder builder;
  builder.Selector()
      .Sequence()
      .Condition([](BtContext &ctx) { return ctx.blackboard->Get<bool>("target_visible"); })
      .Action([](BtContext &) { return BtStatus::Running; }) /* chase */
      .End()
      .Action([](BtContext &) { return BtStatus::Success; }) /* idle */
      .End();
  return builder.Build();
}

void TickGuard(const mosaic::ai::BehaviorTree &tree, mosaic::ai::Blackboard &memory, f32 dt) {
  memory.Set("target_visible", true);
  mosaic::ai::BtContext ctx{.blackboard = &memory, .dt = dt};
  tree.Tick(ctx);
}
```

## 6. Spatial Indexing (`mosaic::spatial`)

Header-only, zero dependencies, headless-safe:
- **`DynamicBvh`** (`<mosaic/spatial/bvh.hpp>`) — Bounding volume hierarchy for static/dynamic queries.
- **`SpatialHash3D`** (`<mosaic/spatial/spatial_hash_3d.hpp>`) — Sparse grid with O(1) tracked updates, layer masks and `QueryKNearest`.

Both answer the same queries with the same parameter order (shape, then callback, then options): `QueryAabb`, `QuerySphere`, `QueryFrustum` (six `glm::vec4` planes), `QueryRay(origin, direction, max_distance, callback)`, `QueryRayClosest`, `QueryNearest`, `Bounds(id)` and `Count()`. Ids are reported once each, in unspecified order. Overlap callbacks may return `false` to stop; ray callbacks may also return a new maximum distance. In hot loops pass a per-worker `SpatialQueryScratch` after the callback to the hash.

```cpp
#include <mosaic/spatial/spatial_hash_3d.hpp>

u32 CountNearby(mosaic::spatial::SpatialHash3D &grid) {
  grid.Insert(1u, glm::vec3{0.0f, 0.0f, 0.0f}, 0.5f);
  grid.Insert(2u, glm::vec3{3.0f, 0.0f, 0.0f}, 0.5f);

  u32 count = 0u;
  grid.QuerySphere({0.0f, 0.0f, 0.0f}, 5.0f, [&count](u64) { ++count; });
  return count; /* 2 */
}
```
