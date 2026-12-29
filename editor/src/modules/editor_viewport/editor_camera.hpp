#pragma once

#include <array>
#include <optional>

#include <glm/gtc/quaternion.hpp>
#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include <mosaic/base/defines.hpp>
#include <mosaic/gfx_3d/ecs_render_sync.hpp>

namespace mosaic::editor {

/// The camera of one viewport. Yaw and pitch are radians as in ecs::CameraComponent. Movement and
/// zoom head for a goal and reach it smoothly, the same whatever the frame rate; turning is
/// immediate.
class EditorCamera {
public:
  static constexpr f32 kFovY = 0.87266463f; // 50 degrees
  static constexpr f32 kNear = 0.1f;
  static constexpr f32 kFar = 1000.0f;
  /// How fast the shown position closes in on the goal, per second.
  static constexpr f32 kDampingRate = 18.0f;

  /// Looks at `focus` from `distance` away.
  EditorCamera(const glm::vec3 &focus, f32 yaw, f32 pitch, f32 distance);

  [[nodiscard]] const glm::vec3 &Position() const noexcept { return position_; }
  /// Where the camera is heading.
  [[nodiscard]] const glm::vec3 &Goal() const noexcept { return goal_; }
  [[nodiscard]] f32 Yaw() const noexcept { return yaw_; }
  [[nodiscard]] f32 Pitch() const noexcept { return pitch_; }
  [[nodiscard]] glm::quat Rotation() const noexcept;
  [[nodiscard]] glm::vec3 Forward() const noexcept;
  [[nodiscard]] glm::vec3 Right() const noexcept;
  [[nodiscard]] glm::vec3 Up() const noexcept;
  [[nodiscard]] f32 FocusDistance() const noexcept { return focus_distance_; }
  /// The point ahead that zoom approaches and orbit turns around.
  [[nodiscard]] glm::vec3 FocusPoint() const noexcept;

  /// Turns in place. Positive yaw turns left, positive pitch up.
  void Look(f32 yaw_delta, f32 pitch_delta) noexcept;
  /// Turns around `pivot`, which stays where it is in the picture.
  void Orbit(const glm::vec3 &pivot, f32 yaw_delta, f32 pitch_delta) noexcept;
  /// Drags the scene by `pixels` in a picture `view_height` pixels high.
  void Pan(const glm::vec2 &pixels, f32 view_height) noexcept;
  /// Positive notches go closer to the focus point, by a share of the distance to it.
  void Dolly(f32 notches) noexcept;
  /// Fits a sphere into a picture of this aspect.
  void Frame(const glm::vec3 &center, f32 radius, f32 aspect) noexcept;
  /// Takes over a position and orientation at once. `right` settles the yaw where `forward` is
  /// straight up or down.
  void Place(const glm::vec3 &position, const glm::vec3 &forward, const glm::vec3 &right) noexcept;
  /// Advances the motion by `dt` seconds while the goal flies at `velocity` world units a second.
  void Update(f32 dt, const glm::vec3 &velocity = glm::vec3(0.0f)) noexcept;
  /// Skips the rest of the way to the goal.
  void Arrive() noexcept { position_ = goal_; }

  [[nodiscard]] gfx_3d::RenderCameraDesc Desc(f32 aspect) const noexcept;

private:
  glm::vec3 position_{0.0f};
  glm::vec3 goal_{0.0f};
  f32 yaw_ = 0.0f;
  f32 pitch_ = 0.0f;
  f32 focus_distance_ = 1.0f;
};

/// Movement input for flying the editor camera.
struct FlyInput {
  bool forward = false;
  bool backward = false;
  bool right = false;
  bool left = false;
  bool up = false;
  bool down = false;
  f32 speed = 8.0f;
};

/// World-space fly velocity for `input`, normalized so diagonal motion keeps `input.speed`.
[[nodiscard]] glm::vec3 FlyVelocity(const EditorCamera &camera, const FlyInput &input) noexcept;

/// The pixel, from the top left of a picture of `size`, at which `point` appears; nothing for a
/// point behind the near plane.
[[nodiscard]] std::optional<glm::vec2> ProjectPoint(const gfx_3d::RenderCameraDesc &camera,
                                                    const glm::vec2 &size,
                                                    const glm::vec3 &point) noexcept;

/// The part of a segment in front of the camera, in pixels.
[[nodiscard]] std::optional<std::array<glm::vec2, 2>>
ProjectSegment(const gfx_3d::RenderCameraDesc &camera, const glm::vec2 &size, const glm::vec3 &from,
               const glm::vec3 &to) noexcept;

/// How far along the ray it enters the box [lo, hi] in the space that `to_box` leads to from the
/// world; nothing when it misses. `direction` has unit length.
[[nodiscard]] std::optional<f32> RayBoxDistance(const glm::vec3 &origin, const glm::vec3 &direction,
                                                const glm::mat4 &to_box, const glm::vec3 &lo,
                                                const glm::vec3 &hi) noexcept;

} // namespace mosaic::editor
