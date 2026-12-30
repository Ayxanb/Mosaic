#pragma once
#include <mosaic/assets/mesh_component.hpp>

// Rendering components: lights and cameras. Mesh
// source metadata belongs to assets/mesh_component.hpp; 2D/UI data belongs to
// gfx_2d/components.hpp.

#include <cmath>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/reflect.hpp>
#include <mosaic/ecs/ecs.hpp>
#include <mosaic/gfx_3d/depth_convention.hpp>
#include <mosaic/math/aabb.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/rhi/types.hpp>

namespace mosaic::ecs {

/// A light placed by its entity's transform. A directional light shines along the entity's -Z axis,
/// as does a spot light.
struct LightComponent {
  rhi::LightType type = rhi::LightType::POINT;
  glm::vec3 color = glm::vec3(1.0f);
  f32 intensity = 1.0f;
  /// World units; point and spot lights with no range are skipped.
  f32 range = 10.0f;
  /// Spot cone half-angles in radians.
  f32 inner_cone_angle = glm::radians(15.0f);
  f32 outer_cone_angle = glm::radians(30.0f);
  bool enabled = true;
};

} // namespace mosaic::ecs

MOSAIC_REFLECT_ENUM(::mosaic::rhi::LightType, DIRECTIONAL, POINT, SPOT)

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::LightComponent)
MOSAIC_REFLECT_FIELD(type)
MOSAIC_REFLECT_FIELD_AS(color, Color)
MOSAIC_REFLECT_FIELD_META(intensity, .min = 0.0)
MOSAIC_REFLECT_FIELD_META(range, .min = 0.0)
MOSAIC_REFLECT_FIELD_META(inner_cone_angle, .hint = FieldHint::Angle, .min = 0.0,
                          .max = glm::radians(89.0))
MOSAIC_REFLECT_FIELD_META(outer_cone_angle, .hint = FieldHint::Angle, .min = 0.0,
                          .max = glm::radians(89.0))
MOSAIC_REFLECT_FIELD(enabled)
MOSAIC_REFLECT_END()

namespace mosaic::ecs {

/// View, projection and their product for one frame, from CameraComponent::ComputeMatrices.
struct CameraMatrices {
  glm::mat4 view = glm::mat4(1.0f);
  glm::mat4 proj = glm::mat4(1.0f);
  glm::mat4 view_proj = glm::mat4(1.0f);
};

/// Camera lens and pose only, with no controller behaviour. The active camera with the highest
/// priority is the world's primary (so a host camera and a play camera can coexist).
struct CameraComponent {
  enum class Projection : u8 { Perspective = 0, Orthographic = 1 };

  glm::vec3 position = {0.0f, 0.0f, 3.0f};
  /// Radians. Zero yaw and pitch look along -Z; positive yaw turns left (about +Y), positive pitch
  /// looks up. The view is degenerate when pitch is +-pi/2.
  f32 yaw = 0.0f;
  f32 pitch = 0.0f;
  Projection projection = Projection::Perspective;
  /// Perspective vertical field of view in radians.
  f32 fov = glm::radians(58.0f);
  /// Orthographic half-height in world units.
  f32 ortho_size = 10.0f;
  /// Positive view-space distances, far_plane beyond near_plane.
  f32 near_plane = 0.15f;
  f32 far_plane = 1000.0f;
  /// The highest priority among active cameras wins.
  i32 priority = 0;
  /// Inactive cameras are skipped by selection.
  bool active = true;

  [[nodiscard]] MOSAIC_INLINE glm::vec3 GetForward() const {
    return glm::normalize(glm::vec3{
        -std::cos(pitch) * std::sin(yaw),
        std::sin(pitch),
        -std::cos(pitch) * std::cos(yaw),
    });
  }

  [[nodiscard]] MOSAIC_INLINE glm::vec3 GetRight() const {
    return glm::normalize(glm::cross(GetForward(), glm::vec3{0.0f, 1.0f, 0.0f}));
  }

  [[nodiscard]] MOSAIC_INLINE glm::mat4 GetViewMatrix() const {
    return glm::lookAt(position, position + GetForward(), glm::vec3{0.0f, 1.0f, 0.0f});
  }

  /// Reverse-Z projection; aspect is width / height.
  [[nodiscard]] MOSAIC_INLINE glm::mat4 GetProjectionMatrix(f32 aspect) const {
    if (projection == Projection::Orthographic) {
      const f32 h = ortho_size;
      const f32 w = h * aspect;
      return gfx_3d::ReverseZOrtho(-w, w, -h, h, near_plane, far_plane);
    }
    return gfx_3d::ReverseZPerspective(fov, aspect, near_plane, far_plane);
  }

  [[nodiscard]] MOSAIC_INLINE glm::mat4 GetViewProjectionMatrix(f32 aspect) const {
    return GetProjectionMatrix(aspect) * GetViewMatrix();
  }

  /// View, projection and view_proj together, evaluating the view matrix once. These use position,
  /// yaw and pitch, not the entity's transform.
  [[nodiscard]] MOSAIC_INLINE CameraMatrices ComputeMatrices(f32 aspect) const {
    CameraMatrices m;
    m.view = GetViewMatrix();
    m.proj = GetProjectionMatrix(aspect);
    m.view_proj = m.proj * m.view;
    return m;
  }
};

} // namespace mosaic::ecs

MOSAIC_REFLECT_ENUM(::mosaic::ecs::CameraComponent::Projection, Perspective, Orthographic)

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::CameraComponent)
MOSAIC_REFLECT_FIELD(position)
MOSAIC_REFLECT_FIELD_AS(yaw, Angle)
MOSAIC_REFLECT_FIELD_META(pitch, .hint = FieldHint::Angle, .min = glm::radians(-89.0),
                          .max = glm::radians(89.0))
MOSAIC_REFLECT_FIELD(projection)
MOSAIC_REFLECT_FIELD_META(fov, .hint = FieldHint::Angle, .min = glm::radians(1.0),
                          .max = glm::radians(170.0))
MOSAIC_REFLECT_FIELD_META(ortho_size, .min = 0.001)
MOSAIC_REFLECT_FIELD_META(near_plane, .min = 0.001)
MOSAIC_REFLECT_FIELD_META(far_plane, .min = 0.001)
MOSAIC_REFLECT_FIELD(priority)
MOSAIC_REFLECT_FIELD(active)
MOSAIC_REFLECT_END()

// Camera controllers belong to the application.
