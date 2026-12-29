include_guard(GLOBAL)

# mosaic_add_game_content(<target> PACKS <directory>...)
#
# Copies the engine's content and the game's packs to content/ next to the program on every build.
# `cmake --install <build> --prefix <folder>` then writes a folder that runs on a computer without
# the SDK or the toolchain: the program, the libraries it loads, content/ and the license notices.
function(mosaic_add_game_content target)
  cmake_parse_arguments(PARSE_ARGV 1 ARG "" "" "PACKS")
  if(ARG_UNPARSED_ARGUMENTS OR NOT ARG_PACKS)
    message(FATAL_ERROR "mosaic_add_game_content(${target}): expected PACKS <directory>...")
  endif()

  set(_commands "")
  foreach(_pack IN ITEMS "${MOSAIC_ENGINE_ROOT}/content/engine" LISTS ARG_PACKS)
    get_filename_component(_pack "${_pack}" ABSOLUTE)
    get_filename_component(_name "${_pack}" NAME)
    if(NOT EXISTS "${_pack}/pack.json")
      message(FATAL_ERROR "mosaic_add_game_content(${target}): ${_pack} has no pack.json")
    endif()
    list(APPEND _commands COMMAND "${CMAKE_COMMAND}" -E copy_directory
      "${_pack}" "$<TARGET_FILE_DIR:${target}>/content/${_name}")
    install(DIRECTORY "${_pack}" DESTINATION content)
  endforeach()
  add_custom_target(${target}_content ALL ${_commands} VERBATIM)
  add_dependencies(${target} ${target}_content)

  if(NOT WIN32)
    set_target_properties(${target} PROPERTIES INSTALL_RPATH "$ORIGIN")
  endif()
  get_filename_component(_toolchain_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
  install(TARGETS ${target}
    RUNTIME_DEPENDENCIES
      DIRECTORIES "${_toolchain_dir}" "${MOSAIC_ENGINE_ROOT}/../../bin"
      PRE_EXCLUDE_REGEXES "^api-ms-" "^ext-ms-"
      POST_EXCLUDE_REGEXES "[/\\\\][Ss]ystem32[/\\\\]" "^/lib" "^/usr/lib"
    RUNTIME DESTINATION .
    LIBRARY DESTINATION .
  )
  install(FILES "${MOSAIC_ENGINE_ROOT}/LICENSE" "${MOSAIC_ENGINE_ROOT}/THIRD_PARTY_LICENSES.md"
    DESTINATION licenses/mosaic)
endfunction()
