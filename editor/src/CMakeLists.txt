add_executable(mosaic_editor main.cpp)
target_link_libraries(mosaic_editor PRIVATE editor_build_flags editor::host editor::core
  editor::assets editor::viewport editor::outliner editor::inspector editor::play
  editor::profiler editor::anim_graph editor::material editor::ai_debug editor::console
  editor::theme_studio editor::code
  mosaic::ai mosaic::animation mosaic::audio mosaic::input mosaic::physics
  mosaic::ui)

set(_content_dir "${PROJECT_BINARY_DIR}/bin/content")
editor_copy_content(editor_engine_content
  "${MOSAIC_ENGINE_ROOT}/content/engine" "${_content_dir}/engine"
  pack.json assets)
editor_copy_content(editor_base_content
  "${PROJECT_SOURCE_DIR}/assets" "${_content_dir}/editor_base"
  pack.json themes fonts keymaps workspaces)
# What the editor compiles a project's shaders with: the cook and the engine's sources to include.
editor_copy_content(editor_engine_shader_sources
  "${MOSAIC_ENGINE_ROOT}/assets" "${_content_dir}" shaders_slang)
add_custom_target(editor_cook_tool
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${PROJECT_BINARY_DIR}/bin"
  COMMAND "${CMAKE_COMMAND}" -E copy_if_different
    "$<TARGET_FILE:mosaic::cook>"
    "${PROJECT_BINARY_DIR}/bin/$<TARGET_FILE_NAME:mosaic::cook>"
  DEPENDS editor_engine_shader_sources
  VERBATIM)
add_dependencies(mosaic_editor editor_engine_content editor_base_content editor_cook_tool
  editor_shaders)

target_link_libraries(mosaic_editor PRIVATE editor::statistics editor::rendering)
