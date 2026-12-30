include_guard(GLOBAL)

# mosaic_deploy_app(<target> PROJECT <dir>)
# Makes the directory of the executable <target> one that can be copied to another machine: puts the
# engine's content and the project's pack.json, assets/ and mods/ into its content/, and for a
# shared SDK on Windows the DLLs beside it. Give the target a RUNTIME_OUTPUT_DIRECTORY of its own.
# Files that the project no longer has stay there until the directory is deleted.
function(mosaic_deploy_app target)
  cmake_parse_arguments(PARSE_ARGV 1 ARG "" "PROJECT" "")
  if(NOT ARG_PROJECT OR ARG_UNPARSED_ARGUMENTS)
    message(FATAL_ERROR "mosaic_deploy_app(<target> PROJECT <dir>)")
  endif()
  get_filename_component(_project "${ARG_PROJECT}" ABSOLUTE)
  set(_content "$<TARGET_FILE_DIR:${target}>/content")

  set(_commands
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
      "${MOSAIC_ENGINE_ROOT}/content/engine" "${_content}/engine"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_content}/project"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
      "${_project}/pack.json" "${_content}/project/pack.json")
  # Configures again when one of them is added later.
  file(GLOB _directories CONFIGURE_DEPENDS LIST_DIRECTORIES true
    "${_project}/assets*" "${_project}/mods*")
  if("${_project}/assets" IN_LIST _directories)
    list(APPEND _commands COMMAND "${CMAKE_COMMAND}" -E copy_directory
      "${_project}/assets" "${_content}/project/assets")
  endif()
  if("${_project}/mods" IN_LIST _directories)
    list(APPEND _commands COMMAND "${CMAKE_COMMAND}" -E copy_directory
      "${_project}/mods" "${_content}/mods")
  endif()

  if(WIN32 AND MOSAIC_LINK_MODE STREQUAL "SHARED")
    # The C++ runtime is the compiler's, shared by the program and the engine.
    set(_libraries "$<TARGET_RUNTIME_DLLS:${target}>")
    get_filename_component(_compiler_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
    foreach(_name IN ITEMS libc++.dll libunwind.dll)
      if(EXISTS "${_compiler_bin}/${_name}")
        list(APPEND _libraries "${_compiler_bin}/${_name}")
      endif()
    endforeach()
    list(APPEND _commands COMMAND "${CMAKE_COMMAND}" -E copy_if_different
      ${_libraries} "$<TARGET_FILE_DIR:${target}>")
  endif()

  # Runs on every build of the target, also when only an asset has changed.
  add_custom_target(${target}_content ${_commands}
    COMMENT "Copying the content of ${target}"
    COMMAND_EXPAND_LISTS
    VERBATIM)
  add_dependencies(${target} ${target}_content)
endfunction()
