include_guard(GLOBAL)

# Builds every editor shader; targets that load them depend on it.
add_custom_target(editor_shaders)

# editor_add_shader(<name> STAGES <vertex|fragment|compute|hull|domain>...)
# Compiles <name>.slang of the calling directory into bin/content/editor_base/shaders.
function(editor_add_shader name)
  cmake_parse_arguments(PARSE_ARGV 1 ARG "" "" "STAGES")
  if(ARG_UNPARSED_ARGUMENTS OR NOT ARG_STAGES)
    message(FATAL_ERROR "editor_add_shader(${name}): expected STAGES <stage>...")
  endif()

  mosaic_add_slang_shader(
    NAME ${name}
    SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/${name}.slang"
    OUTPUT_DIR "${PROJECT_BINARY_DIR}/bin/content/editor_base/shaders"
    STAGES ${ARG_STAGES}
    OUT_FILES_VAR _outputs
  )
  add_custom_target(editor_shader_${name} DEPENDS ${_outputs})
  add_dependencies(editor_shaders editor_shader_${name})
endfunction()
