# Headless bridge between animation and physics: the ground for foot placement, and ragdolls.
mosaic_add_module(
  NAME anim_physics
  SOURCES
    ground.cpp
    humanoid_ragdoll.cpp
    module.cpp
    ragdoll.cpp
  PUBLIC_DEPS mosaic::animation mosaic::physics
  PRIVATE_DEPS mosaic::serialize
)
