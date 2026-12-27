include_guard(GLOBAL)
include(CheckCXXCompilerFlag)

# Flags of every first-party target. Vendor targets must not link it.
add_library(editor_build_flags INTERFACE)
target_link_libraries(editor_build_flags INTERFACE mosaic::build_config)
target_compile_features(editor_build_flags INTERFACE cxx_std_23)
if(MSVC)
  target_compile_options(editor_build_flags INTERFACE
    /W4
    /WX
    /permissive-
    /Zc:__cplusplus
    /utf-8
    /EHs-c-
    /GR-
  )
  target_compile_definitions(editor_build_flags INTERFACE _HAS_EXCEPTIONS=0)
else()
  target_compile_options(editor_build_flags INTERFACE
    -Wall
    -Wextra
    -Wpedantic
    -Werror
    -Wno-missing-field-initializers
    -fno-exceptions
    -fno-rtti
  )
  check_cxx_compiler_flag("-Werror -Wno-c2y-extensions" EDITOR_HAS_NO_C2Y_EXTENSIONS)
  if(EDITOR_HAS_NO_C2Y_EXTENSIONS)
    target_compile_options(editor_build_flags INTERFACE -Wno-c2y-extensions)
  endif()
endif()

if(APPLE)
  set(CMAKE_MACOSX_RPATH ON)
  set(CMAKE_BUILD_RPATH "@loader_path;@loader_path/../lib")
  set(CMAKE_INSTALL_RPATH "@loader_path;@loader_path/../lib")
elseif(UNIX)
  set(CMAKE_BUILD_RPATH "$ORIGIN;$ORIGIN/../lib")
  set(CMAKE_INSTALL_RPATH "$ORIGIN;$ORIGIN/../lib")
endif()

# editor_add_library(<name> SOURCES <file>... [HEADERS <file>...]
#                    [PUBLIC_DEPS <target>...] [PRIVATE_DEPS <target>...])
# Static library editor_<name> with alias editor::<name>; headers are included relative to src/.
function(editor_add_library name)
  cmake_parse_arguments(PARSE_ARGV 1 ARG "" "" "SOURCES;HEADERS;PUBLIC_DEPS;PRIVATE_DEPS")
  if(ARG_UNPARSED_ARGUMENTS OR NOT ARG_SOURCES)
    message(FATAL_ERROR "editor_add_library(${name}): SOURCES is required and every argument "
      "must follow a keyword.")
  endif()

  add_library(editor_${name} STATIC ${ARG_SOURCES} ${ARG_HEADERS})
  add_library(editor::${name} ALIAS editor_${name})
  target_compile_features(editor_${name} PUBLIC cxx_std_23)
  target_include_directories(editor_${name} PUBLIC "${PROJECT_SOURCE_DIR}/src")
  target_link_libraries(editor_${name}
    PUBLIC ${ARG_PUBLIC_DEPS}
    PRIVATE editor_build_flags ${ARG_PRIVATE_DEPS}
  )
endfunction()
