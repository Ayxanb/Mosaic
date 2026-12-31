cmake_minimum_required(VERSION 3.25)
project(MosaicEditor VERSION 0.1.0 LANGUAGES C CXX)

find_package(Mosaic 0.3 CONFIG REQUIRED COMPONENTS
  app ecs scene serialize assets modules platform rhi gfx gfx_3d gfx_2d physics audio animation
  anim_gfx anim_physics ai input ui stats cook)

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

# What the build of a new game project has to match, because the editor loads its library.
foreach(_lang IN ITEMS C CXX)
  cmake_path(GET CMAKE_${_lang}_COMPILER FILENAME _compiler)
  string(REGEX REPLACE "\\.exe$" "" _compiler "${_compiler}")
  list(APPEND EDITOR_TOOLCHAIN_DEFINITIONS "EDITOR_${_lang}_COMPILER=\"${_compiler}\"")
endforeach()
list(APPEND EDITOR_TOOLCHAIN_DEFINITIONS "EDITOR_BUILD_TYPE=\"${CMAKE_BUILD_TYPE}\"")

option(EDITOR_BUILD_LIBFUZZERS
  "Build the libFuzzer harnesses, and everything with ASan and UBSan. Needs Clang and an SDK from a sanitizer preset"
  OFF)
if(EDITOR_BUILD_LIBFUZZERS)
  add_compile_options(-fsanitize=address,fuzzer-no-link -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
  target_compile_options(editor_build_flags INTERFACE
    -fsanitize=undefined -fno-sanitize-recover=all)
endif()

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
