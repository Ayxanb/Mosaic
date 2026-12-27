# 3D PBR scene, lighting, shadow, post-process, culling, and ECS sync passes.
set(_gfx_3d_public_deps mosaic::gfx mosaic::ecs)
if(TARGET mosaic::spatial)
  list(APPEND _gfx_3d_public_deps mosaic::spatial)
endif()

mosaic_add_module(
  NAME gfx_3d
  SOURCES
    clustered_lighting.cpp
    debug_draw.cpp
    decal_pass.cpp
    depth_velocity_pass.cpp
    ecs_render_sync.cpp
    entity_picking.cpp
    forward_3d_pipeline.cpp
    forward_pbr_pass.cpp
    gpu_cull_pass.cpp
    gpu_scene.cpp
    hzb_pyramid_pass.cpp
    material_asset.cpp
    mesh_assets.cpp
    outline_pass.cpp
    particle_3d_pass.cpp
    post_process_pass.cpp
    shadow_pass.cpp
    sky_dome_pass.cpp
    ssao_pass.cpp
    water_surface_pass.cpp
  PUBLIC_DEPS ${_gfx_3d_public_deps}
)
