cmake_minimum_required(VERSION 3.25)
project(MosaicEditor VERSION 0.1.0 LANGUAGES C CXX)

find_package(Mosaic 0.2 CONFIG REQUIRED COMPONENTS
  app ecs scene serialize assets modules platform rhi gfx gfx_3d gfx_2d physics audio animation
  anim_gfx ai input stats cook)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")
include(EditorModule)
include(EditorShaders)
include(EditorContent)
enable_testing()

add_subdirectory(vendor)
add_subdirectory(assets/shaders_slang)

# Optional parts plug in by adding their own CMakeLists.txt.
file(GLOB _editor_module_dirs CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/src/modules/*")
foreach(_dir IN ITEMS
    "${PROJECT_SOURCE_DIR}/src/host"
    "${PROJECT_SOURCE_DIR}/src/rhi_imgui"
    "${PROJECT_SOURCE_DIR}/src/scene_view"
    "${PROJECT_SOURCE_DIR}/src/node_graph"
    "${PROJECT_SOURCE_DIR}/src/shader_tools"
    ${_editor_module_dirs})
  if(EXISTS "${_dir}/CMakeLists.txt")
    add_subdirectory("${_dir}")
  endif()
endforeach()

add_subdirectory(src)
if(EXISTS "${PROJECT_SOURCE_DIR}/tests/CMakeLists.txt")
  add_subdirectory(tests)
endif()
