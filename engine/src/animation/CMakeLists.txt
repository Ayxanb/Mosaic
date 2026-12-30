mosaic_add_module(
  NAME animation
  SOURCES
    anim_graph.cpp
    anim_graph_context.cpp
    anim_graph_eval.cpp
    anim_graph_serialize.cpp
    anim_graph_validate.cpp
    animation_system.cpp
    clip_sampling.cpp
    foot_placement.cpp
    humanoid.cpp
    ik.cpp
    inertialization.cpp
    locomotion.cpp
    montage.cpp
    module.cpp
    pose.cpp
    root_motion.cpp
    skinning.cpp
  PUBLIC_DEPS mosaic::ecs mosaic::assets
  PRIVATE_DEPS mosaic::serialize
)
