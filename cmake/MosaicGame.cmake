include_guard(GLOBAL)

# mosaic_add_game_content(<target> [PACKS <directory>...] [PROJECT <directory>])
#
# Copies the engine's content and the game's to content/ next to the program on every build:
#   PACKS    whole directories with a pack.json, each to content/<name of the directory>
#   PROJECT  the directory of an editor project, which has more in it than content: its pack.json
#            and assets/ to content/project, and its mods/ to content/mods
# Files that the game no longer has stay there until the directory is deleted. With a shared SDK on
# Windows, the DLLs are copied next to the program as well.
#
# `cmake --install <build> --prefix <folder>` then writes a folder that runs on a computer without
# the SDK or the toolchain: the program, the libraries it loads, content/ and the license notices.
# Build the target first if it is not part of the usual build.
function(mosaic_add_game_content target)
  cmake_parse_arguments(PARSE_ARGV 1 ARG "" "PROJECT" "PACKS")
  if(ARG_UNPARSED_ARGUMENTS OR NOT (ARG_PACKS OR ARG_PROJECT))
    message(FATAL_ERROR
      "mosaic_add_game_content(${target}): expected PACKS <directory>... or PROJECT <directory>")
  endif()
  set(_content "$<TARGET_FILE_DIR:${target}>/content")

  set(_commands "")
  foreach(_pack IN ITEMS "${MOSAIC_ENGINE_ROOT}/content/engine" LISTS ARG_PACKS)
    get_filename_component(_pack "${_pack}" ABSOLUTE)
    get_filename_component(_name "${_pack}" NAME)
    if(NOT EXISTS "${_pack}/pack.json")
      message(FATAL_ERROR "mosaic_add_game_content(${target}): ${_pack} has no pack.json")
    endif()
    list(APPEND _commands COMMAND "${CMAKE_COMMAND}" -E copy_directory
      "${_pack}" "${_content}/${_name}")
    install(DIRECTORY "${_pack}" DESTINATION content)
  endforeach()

  if(ARG_PROJECT)
    get_filename_component(_project "${ARG_PROJECT}" ABSOLUTE)
    if(NOT EXISTS "${_project}/pack.json")
      message(FATAL_ERROR "mosaic_add_game_content(${target}): ${_project} has no pack.json")
    endif()
    list(APPEND _commands
      COMMAND "${CMAKE_COMMAND}" -E make_directory "${_content}/project"
      COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${_project}/pack.json" "${_content}/project/pack.json")
    install(FILES "${_project}/pack.json" DESTINATION content/project)
    # Configures again when one of the two is added later.
    file(GLOB _directories CONFIGURE_DEPENDS LIST_DIRECTORIES true
      "${_project}/assets*" "${_project}/mods*")
    if("${_project}/assets" IN_LIST _directories)
      list(APPEND _commands COMMAND "${CMAKE_COMMAND}" -E copy_directory
        "${_project}/assets" "${_content}/project/assets")
      install(DIRECTORY "${_project}/assets" DESTINATION content/project)
    endif()
    if("${_project}/mods" IN_LIST _directories)
      list(APPEND _commands COMMAND "${CMAKE_COMMAND}" -E copy_directory
        "${_project}/mods" "${_content}/mods")
      install(DIRECTORY "${_project}/mods" DESTINATION content)
    endif()
  endif()

  # Runs on every build of the target, also when only an asset has changed.
  add_custom_target(${target}_content ${_commands}
    COMMENT "Copying the content of ${target}"
    VERBATIM)
  add_dependencies(${target} ${target}_content)

  get_filename_component(_toolchain_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
  if(WIN32 AND MOSAIC_LINK_MODE STREQUAL "SHARED")
    # The C++ runtime is the compiler's, shared by the program and the engine.
    set(_libraries "$<TARGET_RUNTIME_DLLS:${target}>")
    foreach(_name IN ITEMS libc++.dll libunwind.dll)
      if(EXISTS "${_toolchain_dir}/${_name}")
        list(APPEND _libraries "${_toolchain_dir}/${_name}")
      endif()
    endforeach()
    add_custom_command(TARGET ${target} POST_BUILD
      COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        ${_libraries} "$<TARGET_FILE_DIR:${target}>"
      COMMAND_EXPAND_LISTS
      VERBATIM)
  endif()

  if(NOT WIN32)
    set_target_properties(${target} PROPERTIES INSTALL_RPATH "$ORIGIN")
  endif()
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
