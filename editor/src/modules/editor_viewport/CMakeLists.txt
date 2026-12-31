editor_add_library(viewport
  SOURCES
    editor_camera.cpp
    gizmo_math.cpp
    markers.cpp
    models.cpp
    overlay_passes.cpp
    scene_counts.cpp
    toolbar.cpp
    viewport.cpp
    viewport_module.cpp
    viewport_report.cpp
    viewport_sky.cpp
  HEADERS
    editor_camera.hpp
    gizmo_math.hpp
    models.hpp
    scene_counts.hpp
    viewport_module.hpp
  PUBLIC_DEPS
    editor::core
    editor::scene_view
    mosaic::gfx
    mosaic::gfx_2d
    mosaic::gfx_3d
    mosaic::modules
    mosaic::rhi
  PRIVATE_DEPS
    editor::theme
    editor::ui
    editor_vendor::icons
    editor_vendor::imgui
    editor_vendor::imguizmo
    mosaic::app
    mosaic::assets
    mosaic::ecs
    mosaic::physics
    mosaic::platform
    mosaic::ui
)

editor_add_shader(viewport_ground STAGES vertex fragment)
editor_add_shader(viewport_selection_mask STAGES vertex fragment)
add_dependencies(editor_viewport editor_shaders)
