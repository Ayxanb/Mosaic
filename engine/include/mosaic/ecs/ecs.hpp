#pragma once

// Public ECS kernel umbrella. Storage and queries are deliberately split into
// focused headers so this file carries no runtime-world or host concerns.

#include <compare>
#include <string_view>

#include <mosaic/base/defines.hpp>
#include <mosaic/ecs/component_id.hpp>
#include <mosaic/ecs/component_traits.hpp>
#include <mosaic/ecs/detail/sparse_set.hpp>
#include <mosaic/ecs/entity.hpp>
#include <mosaic/ecs/query.hpp>
#include <mosaic/ecs/relations.hpp>

namespace mosaic::ecs {

/// Identifies a scheduler stage: a SystemPhase constant or an id from
/// SystemScheduler::RegisterStage(). The scheduler does not hardcode a phase count.
using StageId = u32;

inline constexpr StageId kInvalidStageId = U32_MAX;
inline constexpr StageId kFirstCustomStageId = 1024u;

/// Stage handle with constants for the standard frame pipeline.
struct SystemPhase {
  StageId value = 0u;

  constexpr SystemPhase() noexcept = default;
  constexpr SystemPhase(StageId id) noexcept : value(id) {}

  [[nodiscard]] constexpr explicit operator StageId() const noexcept { return value; }
  [[nodiscard]] constexpr bool operator==(const SystemPhase &) const noexcept = default;
  [[nodiscard]] constexpr auto operator<=>(const SystemPhase &) const noexcept = default;

  static const SystemPhase PreUpdate;
  static const SystemPhase PrePhysics;
  static const SystemPhase Physics;
  static const SystemPhase PostPhysics;
  static const SystemPhase Update;
  static const SystemPhase PostUpdate;
  static const SystemPhase FrameUpdate; // per rendered frame, before on_update
  static const SystemPhase PrepareRender;
  static const SystemPhase Render;
  static const SystemPhase Present;
};

inline constexpr SystemPhase SystemPhase::PreUpdate{0u};
inline constexpr SystemPhase SystemPhase::PrePhysics{1u};
inline constexpr SystemPhase SystemPhase::Physics{2u};
inline constexpr SystemPhase SystemPhase::PostPhysics{3u};
inline constexpr SystemPhase SystemPhase::Update{4u};
inline constexpr SystemPhase SystemPhase::PostUpdate{5u};
inline constexpr SystemPhase SystemPhase::FrameUpdate{6u};
inline constexpr SystemPhase SystemPhase::PrepareRender{7u};
inline constexpr SystemPhase SystemPhase::Render{8u};
inline constexpr SystemPhase SystemPhase::Present{9u};

/// Separates simulation from rendering under one system abstraction and one scheduler.
enum class SystemDomain : u8 {
  Simulation,
  Render,
};

inline constexpr u32 kSystemDomainCount = 2;

} // namespace mosaic::ecs