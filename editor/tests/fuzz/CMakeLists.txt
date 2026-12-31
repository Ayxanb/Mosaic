# The harnesses of the editor's own file formats. They share the mutator and the smoke driver of
# the engine's harnesses. Each is a smoke test; EDITOR_BUILD_LIBFUZZERS adds a libFuzzer binary.
set(_engine_fuzz_dir "${PROJECT_SOURCE_DIR}/../tests/fuzz")

# editor_add_fuzzer(<name> DEPS <target>...)
# fuzz_<name>.cpp with the seeds in corpus/<name>.
function(editor_add_fuzzer name)
  cmake_parse_arguments(PARSE_ARGV 1 ARG "" "" "DEPS")
  if(ARG_UNPARSED_ARGUMENTS OR NOT ARG_DEPS)
    message(FATAL_ERROR "editor_add_fuzzer(${name}): expected DEPS <target>...")
  endif()
  set(smoke editor_fuzz_${name}_smoke)
  add_executable(${smoke} fuzz_${name}.cpp "${_engine_fuzz_dir}/fuzz_smoke_main.cpp")
  add_test(NAME ${smoke} COMMAND ${smoke} "${CMAKE_CURRENT_SOURCE_DIR}/corpus/${name}")
  set_tests_properties(${smoke} PROPERTIES LABELS "fuzz" TIMEOUT 120)
  set(targets ${smoke})
  if(EDITOR_BUILD_LIBFUZZERS)
    add_executable(editor_fuzz_${name} fuzz_${name}.cpp)
    target_compile_definitions(editor_fuzz_${name} PRIVATE FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
    target_link_options(editor_fuzz_${name} PRIVATE -fsanitize=fuzzer)
    list(APPEND targets editor_fuzz_${name})
  endif()
  foreach(target IN LISTS targets)
    target_include_directories(${target} PRIVATE "${PROJECT_SOURCE_DIR}/src" "${_engine_fuzz_dir}")
    target_link_libraries(${target} PRIVATE editor_build_flags ${ARG_DEPS})
  endforeach()
endfunction()

editor_add_fuzzer(project_files
  DEPS editor::core editor::play editor::shell mosaic::app mosaic::platform)
editor_add_fuzzer(documents
  DEPS editor::anim_graph editor::assets editor::material editor::shell editor::theme
       mosaic::animation mosaic::gfx_3d)
editor_add_fuzzer(text DEPS editor::play editor::shader_tools mosaic::app mosaic::assets)
