add_library(editor_test_main OBJECT doctest_main.cpp)
target_link_libraries(editor_test_main
  PUBLIC editor_vendor::doctest
  PRIVATE editor_build_flags
)

# editor_add_test(<name> SOURCES <file>... [DEPS <target>...])
# doctest executable registered with CTest under <name>.
# SLOW lists patterns of test cases. Each gets a CTest entry of its own, <name>_slow<n>, to run
# beside the rest.
function(editor_add_test name)
  cmake_parse_arguments(PARSE_ARGV 1 ARG "" "" "SOURCES;DEPS;SLOW")
  if(ARG_UNPARSED_ARGUMENTS OR NOT ARG_SOURCES)
    message(FATAL_ERROR "editor_add_test(${name}): SOURCES is required and every argument must "
      "follow a keyword.")
  endif()

  add_executable(${name} ${ARG_SOURCES})
  target_include_directories(${name} PRIVATE "${PROJECT_SOURCE_DIR}/src")
  target_link_libraries(${name} PRIVATE editor_test_main editor_build_flags ${ARG_DEPS})
  if(ARG_SLOW)
    list(JOIN ARG_SLOW "," slow)
    add_test(NAME ${name} COMMAND ${name} "--test-case-exclude=${slow}")
    set(index 0)
    foreach(pattern IN LISTS ARG_SLOW)
      math(EXPR index "${index} + 1")
      add_test(NAME ${name}_slow${index} COMMAND ${name} "--test-case=${pattern}")
    endforeach()
  else()
    add_test(NAME ${name} COMMAND ${name})
  endif()
endfunction()

editor_add_test(content_pack_test SOURCES content_pack_test.cpp DEPS mosaic::assets)
target_compile_definitions(content_pack_test PRIVATE
  "EDITOR_SOURCE_ASSETS_DIR=\"${PROJECT_SOURCE_DIR}/assets\""
)

editor_add_test(editor_core_test
  SOURCES
    editor_core_test.cpp
    editor_core_commands_test.cpp
    editor_core_document_test.cpp
    editor_core_random_test.cpp
  DEPS editor::core
  SLOW "random edits*"
)
target_compile_definitions(editor_core_test PRIVATE
  "EDITOR_TEST_TMP=\"${CMAKE_CURRENT_BINARY_DIR}/editor_core_tmp\""
)

editor_add_test(code_tools_test
  SOURCES code_tools_test.cpp
  DEPS editor::code editor::core editor::ui editor::theme mosaic::app mosaic::modules
)
target_compile_definitions(code_tools_test PRIVATE
  "EDITOR_TEST_TMP=\"${CMAKE_CURRENT_BINARY_DIR}/code_tools_tmp\""
  ${EDITOR_TOOLCHAIN_DEFINITIONS}
)

editor_add_test(theme_test SOURCES theme_test.cpp
  DEPS editor::theme mosaic::assets mosaic::platform editor_vendor::imgui editor_vendor::icons
)
target_compile_definitions(theme_test PRIVATE
  "EDITOR_SOURCE_ASSETS_DIR=\"${PROJECT_SOURCE_DIR}/assets\""
  "EDITOR_TEST_TEMP_DIR=\"${CMAKE_CURRENT_BINARY_DIR}/theme_test_files\""
)

editor_add_test(shell_test SOURCES shell_test.cpp
  DEPS editor::shell editor::core editor::theme editor::ui editor_vendor::imgui mosaic::app
       mosaic::assets mosaic::platform)
target_compile_definitions(shell_test PRIVATE
  "EDITOR_SOURCE_ASSETS_DIR=\"${PROJECT_SOURCE_DIR}/assets\""
  "EDITOR_TEST_TMP=\"${CMAKE_CURRENT_BINARY_DIR}/shell_test_tmp\""
)

editor_add_test(scene_report_test SOURCES scene_report_test.cpp
  DEPS editor::viewport editor::core mosaic::gfx_3d)
editor_add_test(rendering_test SOURCES rendering_test.cpp
  DEPS editor::rendering editor::core mosaic::app mosaic::gfx_3d mosaic::physics)
editor_add_test(models_test SOURCES models_test.cpp
  DEPS editor::viewport editor::core mosaic::assets mosaic::ecs mosaic::gfx_3d)
editor_add_test(viewport_test SOURCES viewport_test.cpp
  DEPS editor::viewport editor::core editor_vendor::imgui editor_vendor::imguizmo mosaic::ecs)

# Opens a window, so it is not a CTest: run it by hand.
add_executable(shell_render_check shell_render_check.cpp)
target_include_directories(shell_render_check PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(shell_render_check PRIVATE
  editor_build_flags editor::theme mosaic::app mosaic::assets mosaic::platform mosaic::rhi mosaic::gfx
)
add_dependencies(shell_render_check editor_shaders editor_engine_content editor_base_content)

editor_add_test(imgui_platform_test
  SOURCES imgui_platform_test.cpp
  DEPS editor::rhi_imgui mosaic::platform)

# Opens a window and needs a GPU, so it is run by hand and not by CTest.
add_executable(ui_render_check ui_render_check.cpp)
target_link_libraries(ui_render_check PRIVATE
  editor_build_flags
  editor::rhi_imgui
  editor_vendor::icons
  editor_vendor::implot
  mosaic::app
  mosaic::assets
  mosaic::platform
  mosaic::rhi
  mosaic::gfx
)
add_dependencies(ui_render_check editor_base_content editor_shaders)

# Opens a window and needs a GPU, so it is run by hand and not by CTest.
add_executable(host_render_check host_render_check.cpp)
target_include_directories(host_render_check PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(host_render_check PRIVATE
  editor_build_flags editor::host editor::ui editor::core editor::shell editor::theme
  editor_vendor::imgui editor_vendor::icons mosaic::app mosaic::platform
)
target_compile_definitions(host_render_check PRIVATE
  "EDITOR_CHECK_PROJECT=\"${CMAKE_CURRENT_BINARY_DIR}/host_render_check_project/Harbor\""
  "EDITOR_CHECK_RECOVERY=\"${CMAKE_CURRENT_BINARY_DIR}/host_render_check_recovery\""
)
add_dependencies(host_render_check editor_shaders editor_engine_content editor_base_content)

editor_add_test(inspect_test SOURCES inspect_test.cpp
  DEPS editor::outliner editor::inspector editor::core editor::theme editor::ui
       editor_vendor::imgui mosaic::app mosaic::assets mosaic::modules)
target_compile_definitions(inspect_test PRIVATE
  "EDITOR_SOURCE_ASSETS_DIR=\"${PROJECT_SOURCE_DIR}/assets\""
)

# Opens a window and needs a GPU, so it is run by hand and not by CTest.
add_executable(inspect_render_check inspect_render_check.cpp)
target_include_directories(inspect_render_check PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(inspect_render_check PRIVATE
  editor_build_flags editor::host editor::ui editor::core editor::outliner editor::inspector
  editor_vendor::imgui mosaic::app
)
add_dependencies(inspect_render_check editor_shaders editor_engine_content editor_base_content)

# Opens a window and needs a GPU, so it is run by hand and not by CTest.
add_executable(viewport_render_check viewport_render_check.cpp)
target_include_directories(viewport_render_check PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(viewport_render_check PRIVATE
  editor_build_flags editor::host editor::ui editor::core editor::viewport
  editor_vendor::imgui mosaic::app mosaic::assets mosaic::ecs mosaic::platform
 editor::assets)
target_compile_definitions(viewport_render_check PRIVATE
  "EDITOR_CHECK_SCENE_FILE=\"${CMAKE_CURRENT_BINARY_DIR}/viewport_render_check.scene.json\""
)
add_dependencies(viewport_render_check editor_shaders editor_engine_content editor_base_content)

editor_add_test(assets_test SOURCES assets_test.cpp
  DEPS editor::assets editor::core mosaic::assets)
target_compile_definitions(assets_test PRIVATE
  "EDITOR_TEST_TMP=\"${CMAKE_CURRENT_BINARY_DIR}/assets_test_tmp\""
  "EDITOR_TEST_COOK=\"$<TARGET_FILE:mosaic::cook>\""
)

# Opens a window and needs a GPU, so it is run by hand and not by CTest.
add_executable(assets_render_check assets_render_check.cpp)
target_include_directories(assets_render_check PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(assets_render_check PRIVATE
  editor_build_flags editor::host editor::ui editor::core editor::assets editor::outliner
  editor::inspector editor_vendor::imgui mosaic::app
)
target_compile_definitions(assets_render_check PRIVATE
  "EDITOR_CHECK_DIR=\"${CMAKE_CURRENT_BINARY_DIR}/assets_render_check\""
)
add_dependencies(assets_render_check editor_shaders editor_engine_content editor_base_content
  editor_cook_tool)

# Three builds of one game library, for reloading.
foreach(_revision 1 2 3)
  add_library(play_game_${_revision} MODULE play_game/game.cpp)
  target_compile_definitions(play_game_${_revision} PRIVATE PLAY_GAME_REVISION=${_revision})
  target_link_libraries(play_game_${_revision} PRIVATE
    editor_build_flags mosaic::app mosaic::ecs mosaic::modules mosaic::serialize)
endforeach()

string(REPLACE "\\" "/" _editor_test_prefix_path "${CMAKE_PREFIX_PATH}")
editor_add_test(play_test SOURCES play_test.cpp
  DEPS editor::play editor::core editor::theme editor_vendor::imgui mosaic::ai mosaic::animation
       mosaic::physics mosaic::scene
  SLOW "modular game project*" "game build: a project compiles*" "game build: stopping*")
target_compile_definitions(play_test PRIVATE
  "EDITOR_TEST_TMP=\"${CMAKE_CURRENT_BINARY_DIR}/play_test_tmp\""
  "EDITOR_TEST_GAME_1=\"$<TARGET_FILE:play_game_1>\""
  "EDITOR_TEST_GAME_2=\"$<TARGET_FILE:play_game_2>\""
  "EDITOR_TEST_GAME_3=\"$<TARGET_FILE:play_game_3>\""
  "EDITOR_TEST_CMAKE=\"${CMAKE_COMMAND}\""
  "EDITOR_TEST_BUILD_TYPE=\"${CMAKE_BUILD_TYPE}\""
  "EDITOR_TEST_COMPILER=\"${CMAKE_CXX_COMPILER}\""
  "EDITOR_TEST_PREFIX_PATH=\"${_editor_test_prefix_path}\""
  "EDITOR_TEST_GAME_SOURCE=\"${CMAKE_CURRENT_SOURCE_DIR}/play_game/game.cpp\""
)
add_dependencies(play_test play_game_1 play_game_2 play_game_3)

# Opens a window and needs a GPU, so it is run by hand and not by CTest.
add_executable(play_render_check play_render_check.cpp)
target_include_directories(play_render_check PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(play_render_check PRIVATE
  editor_build_flags editor::host editor::ui editor::core editor::viewport editor::outliner
  editor::inspector editor::play editor_vendor::imgui mosaic::animation mosaic::app mosaic::assets
  mosaic::audio mosaic::ecs mosaic::physics mosaic::platform mosaic::ui
)
target_compile_definitions(play_render_check PRIVATE
  "EDITOR_CHECK_PROJECT=\"${CMAKE_CURRENT_BINARY_DIR}/play_render_check/harbor\""
  "EDITOR_CHECK_GAME=\"$<TARGET_FILE:play_game_1>\""
  "EDITOR_CHECK_PREFIX_PATH=\"${_editor_test_prefix_path}\""
  "EDITOR_CHECK_CMAKE=\"${CMAKE_COMMAND}\""
)
add_dependencies(play_render_check editor_shaders editor_engine_content editor_base_content
  play_game_1)

editor_add_test(profiler_test SOURCES profiler_test.cpp DEPS editor::profiler)

# Opens a window and needs a GPU, so it is run by hand and not by CTest.
add_executable(profiler_render_check profiler_render_check.cpp)
target_include_directories(profiler_render_check PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(profiler_render_check PRIVATE
  editor_build_flags editor::host editor::ui editor::core editor::viewport editor::profiler
  editor_vendor::imgui mosaic::app mosaic::gfx
)
add_dependencies(profiler_render_check editor_shaders editor_engine_content editor_base_content)

editor_add_test(graphs_test SOURCES graphs_test.cpp
  DEPS editor::anim_graph editor::material editor::ai_debug editor::node_graph editor::core
       mosaic::ai mosaic::animation mosaic::app)
target_compile_definitions(graphs_test PRIVATE
  "EDITOR_TEST_TMP=\"${CMAKE_CURRENT_BINARY_DIR}/graphs_test_tmp\""
)

# Opens a window and needs a GPU, so it is run by hand and not by CTest.
add_executable(graphs_render_check graphs_render_check.cpp)
target_include_directories(graphs_render_check PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(graphs_render_check PRIVATE
  editor_build_flags editor::host editor::ui editor::core editor::viewport
  editor::anim_graph editor::material editor::ai_debug editor::node_graph
  editor::outliner editor::assets editor_vendor::imgui mosaic::ai mosaic::animation mosaic::app
)
target_compile_definitions(graphs_render_check PRIVATE
  "EDITOR_TEST_TMP=\"${CMAKE_CURRENT_BINARY_DIR}/graphs_check_tmp\""
)
add_dependencies(graphs_render_check editor_shaders editor_engine_content editor_base_content)

editor_add_test(theme_studio_test SOURCES theme_studio_test.cpp
  DEPS editor::theme_studio editor::core editor::host editor::theme editor_vendor::imgui mosaic::app
       mosaic::assets)
target_compile_definitions(theme_studio_test PRIVATE
  "EDITOR_SOURCE_ASSETS_DIR=\"${PROJECT_SOURCE_DIR}/assets\""
  "EDITOR_TEST_TMP=\"${CMAKE_CURRENT_BINARY_DIR}/theme_studio_test_tmp\""
)
add_dependencies(theme_studio_test editor_engine_content editor_base_content)

# Opens a window and needs a GPU, so it is run by hand and not by CTest.
add_executable(theme_studio_render_check theme_studio_render_check.cpp)
target_include_directories(theme_studio_render_check PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(theme_studio_render_check PRIVATE
  editor_build_flags editor::host editor::ui editor::core editor::viewport editor::outliner
  editor::inspector editor::theme_studio editor_vendor::imgui mosaic::app
)
add_dependencies(theme_studio_render_check editor_shaders editor_engine_content editor_base_content)

add_subdirectory(fuzz)

find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
  add_test(NAME check_editor_layers
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/scripts/check_editor_layers.py")
endif()
