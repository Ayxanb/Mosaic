#pragma once

#include <cstddef>

#include <glm/vec3.hpp>

#include <mosaic/base/error.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>

// The rules of the game, as components and the systems that work on them. They know nothing of
// input, rendering or menus, so they also run in a test or on a server.

struct Player {
  glm::vec3 move{0.0f}; // Wanted direction, at most 1 long.
  mosaic::f32 speed = 6.0f;
};

struct Coin {};

// A resource: there is one, and systems get it from their context.
struct Score {
  std::size_t collected = 0u;
  std::size_t total = 0u;
};

// Physics and these systems run in fixed steps, so the game plays alike at every frame rate.
[[nodiscard]] mosaic::VoidResult RegisterGameplay(mosaic::ecs::EcsRuntime &ecs);

// An arena with a floor at y = 0 and invisible walls that keep the player within `half_size`.
void AddArenaColliders(mosaic::ecs::World &world, mosaic::ecs::Entity floor, mosaic::f32 half_size);
void AddPlayerBody(mosaic::ecs::World &world, mosaic::ecs::Entity player, mosaic::f32 speed);
void AddCoinTrigger(mosaic::ecs::World &world, mosaic::ecs::Entity coin);
