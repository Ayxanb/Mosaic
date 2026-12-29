#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <glm/matrix.hpp>
#include <glm/trigonometric.hpp>

#include <imgui.h>

#include <ImGuizmo.h>

#include <mosaic/ecs/transforms.hpp>

#include "editor_core_fixture.hpp"
#include "modules/editor_viewport/editor_camera.hpp"
#include "modules/editor_viewport/gizmo_math.hpp"
#include "modules/editor_viewport/markers.hpp"

namespace {

using namespace mosaic;
using namespace mosaic::editor;

constexpr f32 kWidth = 800.0f;
constexpr f32 kHeight = 600.0f;
const glm::vec2 kSize{kWidth, kHeight};

[[nodiscard]] bool Near(const glm::vec3 &a, const glm::vec3 &b, f32 tolerance = 1e-4f) {
  return glm::distance(a, b) <= tolerance;
}

[[nodiscard]] EditorCamera ThreeQuarterView() {
  return EditorCamera(glm::vec3(0.0f), glm::radians(35.0f), glm::radians(-25.0f), 8.0f);
}

[[nodiscard]] glm::vec2 Pixel(const gfx_3d::RenderCameraDesc &camera, const glm::vec3 &point) {
  const auto pixel = ProjectPoint(camera, kSize, point);
  REQUIRE(pixel.has_value());
  return *pixel;
}

/// An ImGui context without a renderer, in which ImGuizmo takes scripted mouse input.
class GizmoStage {
public:
  explicit GizmoStage(const gfx_3d::RenderCameraDesc &camera)
      : matrices_(MakeGizmoMatrices(camera)) {
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.DisplaySize = {kWidth, kHeight};
    io.DeltaTime = 1.0f / 60.0f;
    io.IniFilename = nullptr;
  }
  GizmoStage(const GizmoStage &) = delete;
  GizmoStage &operator=(const GizmoStage &) = delete;
  ~GizmoStage() { ImGui::DestroyContext(); }

  /// One frame with the pointer at `mouse`; returns whether the gizmo holds a handle.
  bool Frame(glm::vec2 mouse, bool down, glm::mat4 &matrix, const f32 *snap = nullptr) {
    ImGuiIO &io = ImGui::GetIO();
    io.AddMousePosEvent(mouse.x, mouse.y);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, down);
    ImGui::NewFrame();
    ImGuizmo::BeginFrame();
    ImGui::SetNextWindowPos({0.0f, 0.0f});
    ImGui::SetNextWindowSize({kWidth, kHeight});
    ImGui::Begin("stage", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);
    ImGuizmo::SetDrawlist(ImGui::GetWindowDrawList());
    ImGuizmo::SetRect(0.0f, 0.0f, kWidth, kHeight);
    ImGuizmo::SetOrthographic(false);
    ImGuizmo::SetGizmoSizeClipSpace(2.0f * 100.0f / kWidth);
    ImGuizmo::Manipulate(glm::value_ptr(matrices_.view), glm::value_ptr(matrices_.projection),
                         ImGuizmo::TRANSLATE, ImGuizmo::WORLD, glm::value_ptr(matrix), nullptr,
                         snap);
    const bool held = ImGuizmo::IsUsing();
    ImGui::End();
    ImGui::EndFrame();
    return held;
  }

private:
  GizmoMatrices matrices_;
};

/// Grabs the X arrow of a gizmo at the origin and drags it `pixels` along itself.
[[nodiscard]] glm::vec3 DragAlongX(const EditorCamera &camera, f32 pixels, const f32 *snap) {
  const gfx_3d::RenderCameraDesc desc = camera.Desc(kWidth / kHeight);
  const glm::vec2 center = Pixel(desc, glm::vec3(0.0f));
  const glm::vec2 along = glm::normalize(Pixel(desc, {0.1f, 0.0f, 0.0f}) - center);
  const glm::vec2 handle = center + along * 70.0f;

  GizmoStage stage(desc);
  glm::mat4 matrix(1.0f);
  stage.Frame(handle, false, matrix, snap);
  stage.Frame(handle, false, matrix, snap);
  REQUIRE(stage.Frame(handle, true, matrix, snap));
  stage.Frame(handle + along * pixels, true, matrix, snap);
  stage.Frame(handle + along * pixels, true, matrix, snap);
  stage.Frame(handle + along * pixels, false, matrix, snap);
  return glm::vec3(matrix[3]);
}

/// The world position of an entity, after bringing the matrices up to date.
[[nodiscard]] glm::vec3 WorldPosition(test::Editor &editor, EditId id, u64 frame) {
  world::UpdateTransforms(editor.World(), frame, false);
  return glm::vec3(editor.World().Get<ecs::WorldTransformComponent>(editor.At(id)).world[3]);
}

[[nodiscard]] EditId Make(test::Editor &editor, const char *name, const LocalPose &pose,
                          EditId parent = EditId::None) {
  editor.Run(MakeCreateEntity(editor.ctx, {.name = name, .parent = parent, .pose = pose}));
  return editor.selection.Primary();
}

} // namespace

TEST_CASE("the gizmo's matrices put points where the renderer does, with depth from 0 to 1") {
  const EditorCamera camera = ThreeQuarterView();
  const gfx_3d::RenderCameraDesc desc = camera.Desc(kWidth / kHeight);
  const GizmoMatrices gizmo = MakeGizmoMatrices(desc);

  const auto check = [&](f32 depth, const glm::vec2 &across) {
    const glm::vec3 point = desc.position + camera.Forward() * depth + camera.Right() * across.x +
                            camera.Up() * across.y;
    const glm::vec4 drawn = desc.proj * desc.view * glm::vec4(point, 1.0f);
    const glm::vec4 given = gizmo.projection * gizmo.view * glm::vec4(point, 1.0f);
    CHECK(given.w == doctest::Approx(depth).epsilon(1e-4));
    CHECK(given.x / given.w == doctest::Approx(drawn.x / drawn.w).epsilon(1e-4));
    CHECK(given.y / given.w == doctest::Approx(drawn.y / drawn.w).epsilon(1e-4));
    return std::pair(given.z / given.w, drawn.z / drawn.w);
  };

  const auto [front, front_drawn] = check(5.0f, {1.0f, -0.5f});
  CHECK(front > 0.0f);
  CHECK(front < 1.0f);
  const auto [at_near, near_drawn] = check(EditorCamera::kNear, {0.02f, 0.01f});
  CHECK(at_near == doctest::Approx(0.0f).epsilon(1e-4));
  CHECK(near_drawn == doctest::Approx(1.0f).epsilon(1e-4));
  const auto [at_far, far_drawn] = check(EditorCamera::kFar, {100.0f, 40.0f});
  CHECK(at_far == doctest::Approx(1.0f).epsilon(1e-4));
  CHECK(far_drawn == doctest::Approx(0.0f).epsilon(1e-4));
}

TEST_CASE("ImGuizmo drags an axis with the pointer when given the adapted matrices") {
  const EditorCamera camera = ThreeQuarterView();
  const gfx_3d::RenderCameraDesc desc = camera.Desc(kWidth / kHeight);
  const glm::vec3 moved = DragAlongX(camera, 120.0f, nullptr);

  CHECK(moved.x > 0.5f);
  CHECK(std::abs(moved.y) < 1e-4f);
  CHECK(std::abs(moved.z) < 1e-4f);
  // The point of the arrow that was grabbed has followed the pointer. ImGuizmo keeps the gizmo's
  // size on screen, so that point is farther along the axis the farther away the gizmo has gone.
  const glm::vec2 center = Pixel(desc, glm::vec3(0.0f));
  const glm::vec2 along = glm::normalize(Pixel(desc, {0.1f, 0.0f, 0.0f}) - center);
  f32 low = 0.0f;
  f32 high = 4.0f;
  for (int i = 0; i < 40; ++i) {
    const f32 middle = 0.5f * (low + high);
    (glm::distance(Pixel(desc, {middle, 0.0f, 0.0f}), center) < 70.0f ? low : high) = middle;
  }
  const auto depth = [&](const glm::vec3 &point) {
    return -(desc.view * glm::vec4(point, 1.0f)).z;
  };
  const f32 grabbed = moved.x + low * depth(moved) / depth(glm::vec3(0.0f));
  CHECK(glm::distance(Pixel(desc, {grabbed, 0.0f, 0.0f}), center + along * 190.0f) < 1.5f);
}

TEST_CASE("a snapping drag moves in whole steps") {
  const EditorCamera camera = ThreeQuarterView();
  const glm::vec3 free = DragAlongX(camera, 130.0f, nullptr);
  const std::array<f32, 3> snap{0.5f, 0.5f, 0.5f};
  const glm::vec3 snapped = DragAlongX(camera, 130.0f, snap.data());

  const f32 steps = snapped.x / 0.5f;
  CHECK(steps == doctest::Approx(std::round(steps)).epsilon(1e-4));
  CHECK(std::abs(snapped.x - free.x) <= 0.5f);
  CHECK(std::abs(free.x / 0.5f - std::round(free.x / 0.5f)) > 0.01f);
}

TEST_CASE("the camera moves the same however the time is cut into frames") {
  const glm::vec3 velocity(3.0f, -1.0f, 2.0f);
  const auto run = [&](const std::vector<f32> &steps) {
    EditorCamera camera = ThreeQuarterView();
    camera.Dolly(4.0f);
    camera.Pan({120.0f, -40.0f}, kHeight);
    for (const f32 step : steps) {
      camera.Update(step, velocity);
    }
    return std::pair(camera.Position(), camera.Goal());
  };
  const auto one = run({0.1f});
  const auto many = run(std::vector<f32>(20, 0.005f));
  const auto uneven = run({0.031f, 0.002f, 0.05f, 0.017f});

  CHECK(Near(one.first, many.first));
  CHECK(Near(one.first, uneven.first));
  CHECK(Near(one.second, many.second));
  // It is still on the way, and gets there.
  CHECK(glm::distance(one.first, one.second) > 0.05f);
  EditorCamera camera = ThreeQuarterView();
  camera.Dolly(4.0f);
  for (int i = 0; i < 120; ++i) {
    camera.Update(1.0f / 60.0f);
  }
  CHECK(Near(camera.Position(), camera.Goal()));
}

TEST_CASE("orbiting keeps the pivot in place in the picture") {
  EditorCamera camera = ThreeQuarterView();
  camera.Dolly(3.0f); // still under way, so the shown and the goal position differ
  camera.Update(0.02f);
  const glm::vec3 pivot(1.0f, 0.5f, -2.0f);
  const gfx_3d::RenderCameraDesc before = camera.Desc(kWidth / kHeight);
  const f32 distance = glm::distance(camera.Position(), pivot);

  camera.Orbit(pivot, 0.7f, 0.2f);

  const gfx_3d::RenderCameraDesc after = camera.Desc(kWidth / kHeight);
  CHECK(glm::distance(Pixel(before, pivot), Pixel(after, pivot)) < 0.05f);
  CHECK(glm::distance(camera.Position(), pivot) == doctest::Approx(distance).epsilon(1e-4));
  CHECK(glm::distance(before.position, after.position) > 1.0f);
}

TEST_CASE("framing fits a sphere into wide and tall pictures") {
  const glm::vec3 center(4.0f, 1.0f, -3.0f);
  constexpr f32 kRadius = 2.0f;
  for (const f32 aspect : {2.0f, 0.5f}) {
    EditorCamera camera = ThreeQuarterView();
    camera.Frame(center, kRadius, aspect);
    for (int i = 0; i < 300; ++i) {
      camera.Update(1.0f / 60.0f);
    }
    CHECK(Near(camera.FocusPoint(), center));
    EditorCamera at_once = camera;
    at_once.Frame(center + glm::vec3(5.0f, 0.0f, 0.0f), kRadius, aspect);
    at_once.Arrive();
    CHECK(Near(at_once.FocusPoint(), center + glm::vec3(5.0f, 0.0f, 0.0f)));
    const gfx_3d::RenderCameraDesc desc = camera.Desc(aspect);
    const glm::vec2 size(400.0f * aspect, 400.0f);
    f32 reach = 0.0f;
    for (const glm::vec3 &axis : {camera.Right(), camera.Up()}) {
      for (const f32 sign : {-1.0f, 1.0f}) {
        const auto pixel = ProjectPoint(desc, size, center + axis * (sign * kRadius));
        REQUIRE(pixel.has_value());
        const glm::vec2 from_middle = glm::abs(*pixel - size * 0.5f) / (size * 0.5f);
        CHECK(from_middle.x < 1.0f);
        CHECK(from_middle.y < 1.0f);
        reach = std::max({reach, from_middle.x, from_middle.y});
      }
    }
    CHECK(reach > 0.7f); // and it fills the picture
  }
}

TEST_CASE("dollying approaches the focus point without passing it") {
  EditorCamera camera = ThreeQuarterView();
  const glm::vec3 focus = camera.FocusPoint();
  camera.Dolly(2.0f);
  CHECK(Near(camera.FocusPoint(), focus));
  CHECK(camera.FocusDistance() < 8.0f);
  camera.Dolly(1000.0f);
  CHECK(camera.FocusDistance() > 0.0f);
  CHECK(Near(camera.FocusPoint(), focus));
}

TEST_CASE("a camera placed from another view's axes looks the same way, also straight down") {
  for (const f32 pitch : {-0.4f, glm::radians(-90.0f)}) {
    const EditorCamera source(glm::vec3(0.0f), 1.2f, pitch, 5.0f);
    EditorCamera camera = ThreeQuarterView();
    camera.Place(source.Position(), source.Forward(), source.Right());
    CHECK(Near(camera.Position(), source.Position()));
    CHECK(Near(camera.Forward(), source.Forward(), 1e-3f));
    CHECK(Near(camera.Right(), source.Right(), 1e-3f));
  }
}

TEST_CASE("segments that reach behind the camera are cut at the near plane") {
  const EditorCamera camera = ThreeQuarterView();
  const gfx_3d::RenderCameraDesc desc = camera.Desc(kWidth / kHeight);
  const glm::vec3 ahead = desc.position + camera.Forward() * 4.0f;
  const glm::vec3 behind = desc.position - camera.Forward() * 4.0f + camera.Right();

  CHECK_FALSE(ProjectPoint(desc, kSize, behind).has_value());
  const auto cut = ProjectSegment(desc, kSize, ahead, behind);
  REQUIRE(cut.has_value());
  CHECK(glm::distance((*cut)[0], kSize * 0.5f) < 0.1f);
  CHECK((*cut)[1].x > kSize.x); // runs out of the picture to the right
  CHECK_FALSE(ProjectSegment(desc, kSize, behind, behind + camera.Up()).has_value());
}

TEST_CASE("a ray finds a turned and scaled box at its distance") {
  const glm::mat4 to_box =
      glm::inverse(glm::translate(glm::mat4(1.0f), {0.0f, 0.0f, -10.0f}) *
                   glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), {0.0f, 1.0f, 0.0f}) *
                   glm::scale(glm::mat4(1.0f), {4.0f, 1.0f, 1.0f}));
  const glm::vec3 lo(-0.5f);
  const glm::vec3 hi(0.5f);
  // Turned by a quarter, the long side points along Z.
  const auto hit = RayBoxDistance(glm::vec3(0.0f), {0.0f, 0.0f, -1.0f}, to_box, lo, hi);
  REQUIRE(hit.has_value());
  CHECK(*hit == doctest::Approx(8.0f).epsilon(1e-4));
  CHECK_FALSE(RayBoxDistance(glm::vec3(0.0f), {0.0f, 0.0f, 1.0f}, to_box, lo, hi));
  CHECK_FALSE(RayBoxDistance({1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, to_box, lo, hi));
}

TEST_CASE("a child of a selected entity is moved once, by its parent") {
  test::Editor editor;
  const EditId parent = Make(editor, "parent", {.position = {1.0f, 0.0f, 0.0f}});
  const EditId child = Make(editor, "child", {.position = {0.0f, 2.0f, 0.0f}}, parent);
  const EditId other = Make(editor, "other", {.position = {-3.0f, 0.0f, 1.0f}});
  const glm::vec3 child_before = WorldPosition(editor, child, 1);
  const std::vector<u8> start = editor.Blob();
  const size_t history = editor.undo.Position();
  editor.undo.Seal();

  const std::vector<EditId> selection{child, other, parent};
  const std::vector<DragEntity> gathered =
      GatherDragEntities(editor.World(), editor.directory, selection);
  REQUIRE(gathered.size() == 2u);
  CHECK(gathered[0].id == other);
  CHECK(gathered[1].id == parent);

  // Two steps of one drag, each from the start.
  const glm::mat4 from = glm::translate(glm::mat4(1.0f), {1.0f, 0.0f, 0.0f});
  const glm::vec3 shift(2.0f, 1.0f, -4.0f);
  editor.Run(MakeSetPoses(
      editor.ctx,
      MoveSelection(gathered, from, glm::translate(glm::mat4(1.0f), shift * 0.5f) * from)));
  editor.Run(MakeSetPoses(
      editor.ctx, MoveSelection(gathered, from, glm::translate(glm::mat4(1.0f), shift) * from)));

  CHECK(Near(WorldPosition(editor, child, 2), child_before + shift));
  CHECK(Near(WorldPosition(editor, other, 3), glm::vec3(-3.0f, 0.0f, 1.0f) + shift));
  CHECK(editor.undo.Position() == history + 1);
  editor.undo.Seal();
  editor.Undo();
  // The saved form holds the world matrices too.
  world::UpdateTransforms(editor.World(), 4, false);
  CHECK(editor.Blob() == start);
}

TEST_CASE("a child selected alone moves in the world under a turned and scaled parent") {
  test::Editor editor;
  const EditId parent =
      Make(editor, "parent",
           {.position = {5.0f, 0.0f, 0.0f},
            .rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
            .scale = glm::vec3(2.0f)});
  const EditId child = Make(editor, "child", {.position = {1.0f, 0.0f, 0.0f}}, parent);
  const glm::vec3 before = WorldPosition(editor, child, 1);
  const std::vector<EditId> selection{child};
  const auto gathered = GatherDragEntities(editor.World(), editor.directory, selection);
  REQUIRE(gathered.size() == 1u);

  const glm::mat4 from = glm::translate(glm::mat4(1.0f), before);
  const glm::vec3 shift(0.0f, 3.0f, 1.0f);
  const auto edits = MoveSelection(gathered, from, glm::translate(glm::mat4(1.0f), shift) * from);
  // A move leaves rotation and scale exactly as they were.
  CHECK(edits[0].after.rotation == edits[0].before.rotation);
  CHECK(edits[0].after.scale == edits[0].before.scale);
  editor.Run(MakeSetPoses(editor.ctx, edits));
  CHECK(Near(WorldPosition(editor, child, 2), before + shift));
}

TEST_CASE("turning and scaling act about the pivot") {
  test::Editor editor;
  const EditId pivot = Make(editor, "pivot", {.position = {1.0f, 0.0f, 0.0f}});
  const EditId satellite = Make(editor, "satellite", {.position = {3.0f, 0.0f, 0.0f}});
  world::UpdateTransforms(editor.World(), 1, false);
  const std::vector<EditId> selection{satellite, pivot};
  const auto gathered = GatherDragEntities(editor.World(), editor.directory, selection);
  REQUIRE(gathered.size() == 2u);
  const glm::mat4 from = glm::translate(glm::mat4(1.0f), {1.0f, 0.0f, 0.0f});

  const glm::quat quarter = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
  const auto turned = MoveSelection(gathered, from, from * glm::mat4_cast(quarter));
  CHECK(Near(turned[0].after.position, {1.0f, 0.0f, -2.0f}));
  CHECK(Near(turned[1].after.position, {1.0f, 0.0f, 0.0f}));
  CHECK(std::abs(glm::dot(turned[0].after.rotation, quarter)) == doctest::Approx(1.0f));
  CHECK(std::abs(glm::dot(turned[1].after.rotation, quarter)) == doctest::Approx(1.0f));

  const auto scaled = MoveSelection(gathered, from, glm::scale(from, {3.0f, 1.0f, 1.0f}));
  CHECK(Near(scaled[0].after.position, {7.0f, 0.0f, 0.0f}));
  CHECK(Near(scaled[1].after.position, {1.0f, 0.0f, 0.0f}));
  CHECK(Near(scaled[0].after.scale, {3.0f, 1.0f, 1.0f}));

  // A gizmo that has not moved changes nothing at all.
  for (const PoseEdit &edit : MoveSelection(gathered, from, from)) {
    CHECK(edit.after == edit.before);
  }
}

TEST_CASE("entities without a mesh have markers where they are seen, the nearest on top") {
  test::Editor editor;
  const EditorCamera camera(glm::vec3(0.0f), 0.0f, 0.0f, 10.0f);
  const gfx_3d::RenderCameraDesc desc = camera.Desc(kWidth / kHeight);
  const EditId far = Make(editor, "far", {.position = {0.0f, 0.0f, -5.0f}});
  const EditId near = Make(editor, "near", {.position = {0.0f, 0.0f, 2.0f}});
  const EditId aside = Make(editor, "aside", {.position = {3.0f, 0.0f, 0.0f}});
  REQUIRE(Make(editor, "behind", {.position = {0.0f, 0.0f, 30.0f}}) != EditId::None);
  world::UpdateTransforms(editor.World(), 1, false);
  const gfx_3d::GpuScene scene;

  const std::vector<Marker> markers =
      CollectMarkers(editor.World(), editor.directory, scene, desc, kSize);
  REQUIRE(markers.size() == 3u);
  CHECK(markers.front().id == far);
  CHECK(markers.back().id == near);

  CHECK(PickMarker(markers, kSize * 0.5f, 12.0f) == near);
  CHECK(PickMarker(markers, Pixel(desc, {3.0f, 0.0f, 0.0f}), 12.0f) == aside);
  CHECK_FALSE(PickMarker(markers, {10.0f, 10.0f}, 12.0f).has_value());
}

TEST_CASE("of too many entities the nearest have markers") {
  test::Editor editor;
  const EditorCamera camera(glm::vec3(0.0f), 0.0f, 0.0f, 10.0f);
  for (size_t i = 0; i < kMaxMarkers + 50u; ++i) {
    const ecs::Entity entity = editor.World().Create();
    editor.World().Add<ecs::TransformComponent>(
        entity,
        ecs::TransformComponent{.position = {0.0f, 0.0f, -0.1f * static_cast<f32>(i % 400u)}});
    editor.World().Add<ecs::WorldTransformComponent>(entity);
  }
  world::UpdateTransforms(editor.World(), 1, false);
  const gfx_3d::GpuScene scene;
  const std::vector<Marker> markers =
      CollectMarkers(editor.World(), editor.directory, scene, camera.Desc(kWidth / kHeight), kSize);
  REQUIRE(markers.size() == kMaxMarkers);
  CHECK(std::ranges::is_sorted(markers, std::ranges::greater{}, &Marker::distance));
  CHECK(markers.back().distance == doctest::Approx(10.0f));
  CHECK(markers.front().distance == doctest::Approx(44.9f).epsilon(1e-4));
}

TEST_CASE(
    "fly velocity moves horizontally, rises on up, descends on down, and normalizes diagonals") {
  const EditorCamera camera(glm::vec3(0.0f), 0.0f, 0.0f, 10.0f);
  constexpr f32 kSpeed = 8.0f;

  CHECK(Near(FlyVelocity(camera, FlyInput{.speed = kSpeed}), glm::vec3(0.0f)));
  CHECK(Near(FlyVelocity(camera, FlyInput{.up = true, .speed = kSpeed}),
             glm::vec3(0.0f, kSpeed, 0.0f)));
  CHECK(Near(FlyVelocity(camera, FlyInput{.down = true, .speed = kSpeed}),
             glm::vec3(0.0f, -kSpeed, 0.0f)));
  CHECK(Near(FlyVelocity(camera, FlyInput{.up = true, .down = true, .speed = kSpeed}),
             glm::vec3(0.0f)));

  const glm::vec3 diag =
      FlyVelocity(camera, FlyInput{.forward = true, .up = true, .speed = kSpeed});
  CHECK(glm::length(diag) == doctest::Approx(kSpeed).epsilon(1e-4));
  CHECK(glm::dot(diag, camera.Forward()) > 0.0f);
  CHECK(diag.y > 0.0f);
}
