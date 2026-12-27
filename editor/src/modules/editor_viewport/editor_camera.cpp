#include "modules/editor_viewport/editor_camera.hpp"

#include <algorithm>
#include <cmath>

#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/matrix.hpp>

#include <mosaic/gfx_3d/depth_convention.hpp>

namespace mosaic::editor {

namespace {

constexpr f32 kMaxPitch = 1.5707963f;
constexpr f32 kDollyStep = 0.85f;
constexpr f32 kMinDistance = 0.2f;
constexpr f32 kMaxDistance = 2000.0f;

[[nodiscard]] glm::quat Orientation(f32 yaw, f32 pitch) noexcept {
  return glm::angleAxis(yaw, glm::vec3(0.0f, 1.0f, 0.0f)) *
         glm::angleAxis(pitch, glm::vec3(1.0f, 0.0f, 0.0f));
}

[[nodiscard]] glm::vec2 ToPixel(const glm::vec4 &clip, const glm::vec2 &size) noexcept {
  const glm::vec2 ndc = glm::vec2(clip) / clip.w;
  return {(0.5f + 0.5f * ndc.x) * size.x, (0.5f - 0.5f * ndc.y) * size.y};
}

} // namespace

EditorCamera::EditorCamera(const glm::vec3 &focus, f32 yaw, f32 pitch, f32 distance)
    : yaw_(yaw), pitch_(pitch), focus_distance_(distance) {
  position_ = focus - Forward() * distance;
  goal_ = position_;
}

glm::quat EditorCamera::Rotation() const noexcept { return Orientation(yaw_, pitch_); }

glm::vec3 EditorCamera::Forward() const noexcept {
  return Rotation() * glm::vec3(0.0f, 0.0f, -1.0f);
}

glm::vec3 EditorCamera::Right() const noexcept { return Rotation() * glm::vec3(1.0f, 0.0f, 0.0f); }

glm::vec3 EditorCamera::Up() const noexcept { return Rotation() * glm::vec3(0.0f, 1.0f, 0.0f); }

glm::vec3 EditorCamera::FocusPoint() const noexcept { return goal_ + Forward() * focus_distance_; }

void EditorCamera::Look(f32 yaw_delta, f32 pitch_delta) noexcept {
  yaw_ += yaw_delta;
  pitch_ = std::clamp(pitch_ + pitch_delta, -kMaxPitch, kMaxPitch);
}

void EditorCamera::Orbit(const glm::vec3 &pivot, f32 yaw_delta, f32 pitch_delta) noexcept {
  const glm::quat before = Rotation();
  Look(yaw_delta, pitch_delta);
  const glm::quat turn = Rotation() * glm::inverse(before);
  position_ = pivot + turn * (position_ - pivot);
  goal_ = pivot + turn * (goal_ - pivot);
}

void EditorCamera::Pan(const glm::vec2 &pixels, f32 view_height) noexcept {
  if (view_height <= 0.0f) {
    return;
  }
  const f32 per_pixel = 2.0f * focus_distance_ * std::tan(0.5f * kFovY) / view_height;
  goal_ += (Up() * pixels.y - Right() * pixels.x) * per_pixel;
}

void EditorCamera::Dolly(f32 notches) noexcept {
  const glm::vec3 focus = FocusPoint();
  focus_distance_ =
      std::clamp(focus_distance_ * std::pow(kDollyStep, notches), kMinDistance, kMaxDistance);
  goal_ = focus - Forward() * focus_distance_;
}

void EditorCamera::Frame(const glm::vec3 &center, f32 radius, f32 aspect) noexcept {
  const f32 vertical = 0.5f * kFovY;
  const f32 half = std::min(vertical, std::atan(std::tan(vertical) * aspect));
  focus_distance_ = std::clamp(1.15f * radius / std::sin(half), kMinDistance, kMaxDistance);
  goal_ = center - Forward() * focus_distance_;
}

void EditorCamera::Place(const glm::vec3 &position, const glm::vec3 &forward,
                         const glm::vec3 &right) noexcept {
  position_ = position;
  goal_ = position;
  yaw_ = std::atan2(-right.z, right.x);
  pitch_ = std::atan2(forward.y, std::hypot(forward.x, forward.z));
}

void EditorCamera::Update(f32 dt, const glm::vec3 &velocity) noexcept {
  if (dt <= 0.0f) {
    return;
  }
  // The exact response to a goal that moves evenly during the step, so that how the time is cut
  // into frames does not matter.
  const glm::vec3 next = goal_ + velocity * dt;
  const glm::vec3 lag = velocity / kDampingRate;
  position_ = next - lag + (position_ - goal_ + lag) * std::exp(-kDampingRate * dt);
  goal_ = next;
}

gfx_3d::RenderCameraDesc EditorCamera::Desc(f32 aspect) const noexcept {
  gfx_3d::RenderCameraDesc desc;
  desc.view = glm::inverse(glm::translate(glm::mat4(1.0f), position_) * glm::mat4_cast(Rotation()));
  desc.proj = gfx_3d::ReverseZPerspective(kFovY, aspect, kNear, kFar);
  desc.position = position_;
  desc.fovy_rad = kFovY;
  desc.near_z = kNear;
  desc.far_z = EditorCamera::kFar;
  return desc;
}

glm::vec3 FlyVelocity(const EditorCamera &camera, const FlyInput &input) noexcept {
  const auto axis = [](bool positive, bool negative) noexcept {
    return (positive ? 1.0f : 0.0f) - (negative ? 1.0f : 0.0f);
  };
  const glm::vec3 heading = camera.Forward() * axis(input.forward, input.backward) +
                            camera.Right() * axis(input.right, input.left) +
                            glm::vec3(0.0f, axis(input.up, input.down), 0.0f);
  if (glm::dot(heading, heading) > 1e-6f) {
    return glm::normalize(heading) * input.speed;
  }
  return glm::vec3(0.0f);
}

std::optional<glm::vec2> ProjectPoint(const gfx_3d::RenderCameraDesc &camera, const glm::vec2 &size,
                                      const glm::vec3 &point) noexcept {
  const glm::vec4 view = camera.view * glm::vec4(point, 1.0f);
  if (-view.z < camera.near_z) {
    return std::nullopt;
  }
  return ToPixel(camera.proj * view, size);
}

std::optional<std::array<glm::vec2, 2>> ProjectSegment(const gfx_3d::RenderCameraDesc &camera,
                                                       const glm::vec2 &size, const glm::vec3 &from,
                                                       const glm::vec3 &to) noexcept {
  glm::vec4 a = camera.view * glm::vec4(from, 1.0f);
  glm::vec4 b = camera.view * glm::vec4(to, 1.0f);
  const f32 limit = -camera.near_z;
  if (a.z > limit && b.z > limit) {
    return std::nullopt;
  }
  if (a.z > limit) {
    a = glm::mix(a, b, (limit - a.z) / (b.z - a.z));
  } else if (b.z > limit) {
    b = glm::mix(b, a, (limit - b.z) / (a.z - b.z));
  }
  return std::array<glm::vec2, 2>{ToPixel(camera.proj * a, size), ToPixel(camera.proj * b, size)};
}

std::optional<f32> RayBoxDistance(const glm::vec3 &origin, const glm::vec3 &direction,
                                  const glm::mat4 &to_box, const glm::vec3 &lo,
                                  const glm::vec3 &hi) noexcept {
  // In the box's own space the ray parameter still counts world units.
  const glm::vec3 start(to_box * glm::vec4(origin, 1.0f));
  const glm::vec3 step(to_box * glm::vec4(direction, 0.0f));
  f32 enter = 0.0f;
  f32 leave = EditorCamera::kFar;
  for (int axis = 0; axis < 3; ++axis) {
    if (std::abs(step[axis]) < 1e-12f) {
      if (start[axis] < lo[axis] || start[axis] > hi[axis]) {
        return std::nullopt;
      }
      continue;
    }
    const f32 first = (lo[axis] - start[axis]) / step[axis];
    const f32 second = (hi[axis] - start[axis]) / step[axis];
    enter = std::max(enter, std::min(first, second));
    leave = std::min(leave, std::max(first, second));
  }
  if (enter > leave) {
    return std::nullopt;
  }
  return enter;
}

} // namespace mosaic::editor
