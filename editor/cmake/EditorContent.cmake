include_guard(GLOBAL)

# editor_copy_content(<target> <source dir> <destination dir> <entry>...)
# Target that mirrors the named files and directories of <source dir> into <destination dir>,
# copying a file again when it changes. Entries that do not exist are skipped. Copies have the time
# of their source: a newly installed SDK has files that are older than a copy made before, and that
# copy would otherwise count as up to date.
function(editor_copy_content target source_dir destination_dir)
  set(_outputs "")
  foreach(_entry IN LISTS ARGN)
    set(_path "${source_dir}/${_entry}")
    if(IS_DIRECTORY "${_path}")
      file(GLOB_RECURSE _files CONFIGURE_DEPENDS RELATIVE "${source_dir}" "${_path}/*")
    elseif(EXISTS "${_path}")
      set(_files "${_entry}")
    else()
      set(_files "")
    endif()
    foreach(_file IN LISTS _files)
      set(_output "${destination_dir}/${_file}")
      get_filename_component(_directory "${_output}" DIRECTORY)
      add_custom_command(
        OUTPUT "${_output}"
        COMMAND "${CMAKE_COMMAND}" "-DFROM=${source_dir}/${_file}" "-DTO=${_directory}"
                -P "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/CopyFile.cmake"
        DEPENDS "${source_dir}/${_file}"
        VERBATIM
      )
      list(APPEND _outputs "${_output}")
    endforeach()
  endforeach()
  add_custom_target(${target} DEPENDS ${_outputs})
endfunction()

# Programs find the DLLs of a shared SDK, and the C++ runtime they share with it, in their own
# directory. Every target that links editor_build_flags waits for them.
if(WIN32 AND MOSAIC_LINK_MODE STREQUAL "SHARED")
  get_filename_component(_sdk_bin "${MOSAIC_ENGINE_ROOT}/../../bin" ABSOLUTE)
  file(GLOB _sdk_dlls CONFIGURE_DEPENDS RELATIVE "${_sdk_bin}" "${_sdk_bin}/*.dll")
  editor_copy_content(editor_sdk_libraries
    "${_sdk_bin}" "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}" ${_sdk_dlls})
  get_filename_component(_compiler_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
  editor_copy_content(editor_cxx_libraries
    "${_compiler_bin}" "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}" libc++.dll libunwind.dll)
  add_dependencies(editor_build_flags editor_sdk_libraries editor_cxx_libraries)
endif()
