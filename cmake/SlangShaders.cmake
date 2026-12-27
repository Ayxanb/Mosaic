include_guard(GLOBAL)

# Multi-target offline shader compilation pipeline. Every shader is compiled by
# `mosaic-cook cook-shader`, which runs slangc:
#   .slang -> .spv (+ .spv.json binding and block-size sidecar)
#   optional targets via MOSAIC_SHADER_TARGETS: spirv, dxil, metal
#   optional native Slang reflection via REFLECTION_JSON / MOSAIC_SLANG_REFLECTION_JSON
# mosaic-cook is the in-tree (or imported) mosaic_cook target and is built for the host before
# any shader. A cross build must set MOSAIC_COOK_EXECUTABLE to a host mosaic-cook instead.

set(MOSAIC_SHADER_TARGETS "spirv" CACHE STRING
  "Semicolon-separated Slang shader compilation targets (spirv;dxil;metal)")
option(MOSAIC_SLANG_REFLECTION_JSON
  "Emit native slangc -reflection-json sidecars alongside compiled shaders" OFF)
set(MOSAIC_COOK_EXECUTABLE "" CACHE FILEPATH
  "Host mosaic-cook used instead of the mosaic_cook target (required when cross-compiling)")

function(mosaic_find_slangc out_var)
  set(MOSAIC_SLANGC_EXECUTABLE "" CACHE FILEPATH "Path to the Slang compiler (slangc)")
  if(EXISTS "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/deps/Slang.cmake")
    include("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/deps/Slang.cmake")
    mosaic_find_slangc_executable(_slangc)
  elseif(MOSAIC_SLANGC_EXECUTABLE)
    set(_slangc "${MOSAIC_SLANGC_EXECUTABLE}")
  else()
    find_program(_slangc NAMES slangc)
  endif()

  if(NOT _slangc)
    message(FATAL_ERROR
      "slangc not found. Install Slang or set -DMOSAIC_SLANGC_EXECUTABLE=/path/to/slangc, "
      "or configure with -DMOSAIC_ENABLE_SLANG_SHADERS=OFF.")
  endif()

  set("${out_var}" "${_slangc}" PARENT_SCOPE)
endfunction()

# Sets out_command to the mosaic-cook to run and out_depends to what shader outputs depend on;
# out_command is empty when no runnable mosaic-cook exists.
function(mosaic_find_cook out_command out_depends)
  set(_command "")
  set(_depends "")
  if(MOSAIC_COOK_EXECUTABLE)
    set(_command "${MOSAIC_COOK_EXECUTABLE}")
    set(_depends "${MOSAIC_COOK_EXECUTABLE}")
  elseif(TARGET mosaic_cook AND (NOT CMAKE_CROSSCOMPILING OR CMAKE_CROSSCOMPILING_EMULATOR))
    # Naming the target lets CMake prefix the emulator and order the build after the tool.
    set(_command mosaic_cook)
    set(_depends mosaic_cook)
  endif()
  set("${out_command}" "${_command}" PARENT_SCOPE)
  set("${out_depends}" "${_depends}" PARENT_SCOPE)
endfunction()

# ENTRY_OVERRIDES takes <stage>:<entry> pairs (e.g. fragment:fragmentMainOpaque) that replace
# the default <stage>Main entry point; outputs are still named <NAME>.<stage>.<ext>.
function(mosaic_add_slang_shader)
  set(options REFLECTION_JSON)
  set(one_value_args NAME SOURCE OUTPUT_DIR SLANGC OUT_FILES_VAR)
  set(multi_value_args STAGES INCLUDE_DIRS TARGETS ENTRY_OVERRIDES)
  cmake_parse_arguments(PARSE_ARGV 0 SHD "${options}" "${one_value_args}" "${multi_value_args}")

  if(NOT SHD_NAME OR NOT SHD_SOURCE OR NOT SHD_OUTPUT_DIR OR NOT SHD_STAGES)
    message(FATAL_ERROR
      "mosaic_add_slang_shader(): NAME, SOURCE, OUTPUT_DIR, and STAGES are required.")
  endif()

  foreach(_override IN LISTS SHD_ENTRY_OVERRIDES)
    if(NOT _override MATCHES "^([a-z]+):([A-Za-z_][A-Za-z0-9_]*)$" OR NOT CMAKE_MATCH_1 IN_LIST SHD_STAGES)
      message(FATAL_ERROR
        "mosaic_add_slang_shader(${SHD_NAME}): invalid ENTRY_OVERRIDES item '${_override}' "
        "(expected <stage>:<entry> for a stage listed in STAGES).")
    endif()
  endforeach()

  if(NOT EXISTS "${SHD_SOURCE}")
    message(FATAL_ERROR "Missing Slang shader source: ${SHD_SOURCE}")
  endif()

  if(SHD_SLANGC)
    set(_slangc "${SHD_SLANGC}")
  else()
    mosaic_find_slangc(_slangc)
  endif()

  mosaic_find_cook(_cook _cook_depends)
  if(NOT _cook)
    message(FATAL_ERROR
      "mosaic_add_slang_shader(${SHD_NAME}): no runnable mosaic-cook. Configure with "
      "-DMOSAIC_BUILD_TOOLS=ON, or set MOSAIC_COOK_EXECUTABLE to a host mosaic-cook.")
  endif()

  if(SHD_TARGETS)
    set(_targets ${SHD_TARGETS})
  else()
    set(_targets ${MOSAIC_SHADER_TARGETS})
  endif()

  if(NOT _targets)
    message(FATAL_ERROR
      "mosaic_add_slang_shader(${SHD_NAME}): MOSAIC_SHADER_TARGETS is empty.")
  endif()

  set(_emit_slang_reflection FALSE)
  if(SHD_REFLECTION_JSON OR MOSAIC_SLANG_REFLECTION_JSON)
    set(_emit_slang_reflection TRUE)
  endif()

  set(_include_args --include "${MOSAIC_ENGINE_ROOT}/assets/shaders_slang")
  foreach(_dir IN LISTS SHD_INCLUDE_DIRS)
    list(APPEND _include_args --include "${_dir}")
  endforeach()

  set(_dep_dir "${CMAKE_CURRENT_BINARY_DIR}/slang_deps/${SHD_NAME}")
  set(_generated "")

  foreach(_raw_target IN LISTS _targets)
    string(TOLOWER "${_raw_target}" _target)
    if(NOT _target STREQUAL "spirv" AND NOT _target STREQUAL "dxil" AND NOT _target STREQUAL "metal")
      message(FATAL_ERROR
        "mosaic_add_slang_shader(${SHD_NAME}): unsupported target '${_raw_target}' "
        "(expected spirv, dxil, or metal).")
    endif()

    foreach(_stage IN LISTS SHD_STAGES)
      if(_stage STREQUAL "vertex")
        set(_entry "vertexMain")
      elseif(_stage STREQUAL "fragment")
        set(_entry "fragmentMain")
      elseif(_stage STREQUAL "compute")
        set(_entry "computeMain")
      elseif(_stage STREQUAL "hull")
        set(_entry "hullMain")
      elseif(_stage STREQUAL "domain")
        set(_entry "domainMain")
      else()
        message(FATAL_ERROR "mosaic_add_slang_shader(${SHD_NAME}): unsupported stage '${_stage}'.")
      endif()
      foreach(_override IN LISTS SHD_ENTRY_OVERRIDES)
        if(_override MATCHES "^${_stage}:(.+)$")
          set(_entry "${CMAKE_MATCH_1}")
        endif()
      endforeach()

      set(_depfile "${_dep_dir}/${_stage}.${_target}.d")
      if(_target STREQUAL "spirv")
        set(_ext spv)
      else()
        set(_ext "${_target}")
      endif()
      set(_shader_out "${SHD_OUTPUT_DIR}/${SHD_NAME}.${_stage}.${_ext}")
      set(_cmd_outputs "${_shader_out}")
      set(_reflection_args "")
      if(_target STREQUAL "spirv")
        list(APPEND _cmd_outputs "${_shader_out}.json")
        list(APPEND _reflection_args --reflect "${_shader_out}.json")
      endif()
      if(_emit_slang_reflection)
        set(_slang_reflect_out "${SHD_OUTPUT_DIR}/${SHD_NAME}.${_stage}.${_target}.reflect.json")
        list(APPEND _cmd_outputs "${_slang_reflect_out}")
        list(APPEND _reflection_args --slang-reflect "${_slang_reflect_out}")
      endif()

      add_custom_command(
        OUTPUT ${_cmd_outputs}
        COMMAND ${_cook} cook-shader "${SHD_SOURCE}" "${_shader_out}"
          --slangc "${_slangc}"
          --target "${_target}"
          --entry "${_entry}"
          --stage "${_stage}"
          $<IF:$<CONFIG:Debug>,--debug,--release>
          ${_include_args}
          ${_reflection_args}
          --depfile "${_depfile}"
        DEPENDS "${SHD_SOURCE}" ${_cook_depends}
        DEPFILE "${_depfile}"
        COMMENT "Compiling Slang shader ${SHD_NAME} (${_stage}, ${_target})"
        VERBATIM
      )

      list(APPEND _generated ${_cmd_outputs})
    endforeach()
  endforeach()

  if(SHD_OUT_FILES_VAR)
    set("${SHD_OUT_FILES_VAR}" "${_generated}" PARENT_SCOPE)
  endif()
endfunction()

function(mosaic_add_engine_slang_shaders)
  if(NOT MOSAIC_ENABLE_GFX OR NOT MOSAIC_ENABLE_SLANG_SHADERS)
    return()
  endif()

  mosaic_find_cook(_cook _cook_depends)
  if(NOT _cook)
    if(NOT MOSAIC_BUILD_TOOLS)
      message(STATUS "Skipping engine Slang shaders: mosaic-cook is disabled (MOSAIC_BUILD_TOOLS=OFF).")
      return()
    endif()
    message(FATAL_ERROR
      "Offline shader compilation needs a mosaic-cook that runs on the build host. Set "
      "MOSAIC_COOK_EXECUTABLE or CMAKE_CROSSCOMPILING_EMULATOR, or configure with "
      "-DMOSAIC_ENABLE_SLANG_SHADERS=OFF.")
  endif()

  mosaic_find_slangc(_slangc)
  set(_src_dir "${MOSAIC_ENGINE_ROOT}/assets/shaders_slang")
  set(_out_dir "${PROJECT_BINARY_DIR}/bin/content/engine/assets/shaders")
  set(_all_outputs "")

  foreach(_prog IN ITEMS ui_quad debug_line)
    if(NOT EXISTS "${_src_dir}/${_prog}.slang")
      message(FATAL_ERROR "Missing Slang shader source: ${_src_dir}/${_prog}.slang")
    endif()
    mosaic_add_slang_shader(
      NAME "${_prog}"
      SOURCE "${_src_dir}/${_prog}.slang"
      OUTPUT_DIR "${_out_dir}"
      SLANGC "${_slangc}"
      STAGES vertex fragment
      OUT_FILES_VAR _prog_outputs
    )
    list(APPEND _all_outputs ${_prog_outputs})
  endforeach()

  foreach(_prog IN ITEMS shadow_depth depth_velocity)
    if(NOT EXISTS "${_src_dir}/${_prog}.slang")
      message(FATAL_ERROR "Missing Slang shader source: ${_src_dir}/${_prog}.slang")
    endif()
    mosaic_add_slang_shader(
      NAME "${_prog}"
      SOURCE "${_src_dir}/${_prog}.slang"
      OUTPUT_DIR "${_out_dir}"
      SLANGC "${_slangc}"
      STAGES vertex fragment
      OUT_FILES_VAR _prog_outputs
    )
    list(APPEND _all_outputs ${_prog_outputs})
  endforeach()

  foreach(_prog IN ITEMS sky_dome forward_pbr bloom_downsample bloom_upsample tonemap_post ssao ssao_blur taa_resolve fxaa_cas_post water_surface decal outline particle_3d)
    if(NOT EXISTS "${_src_dir}/${_prog}.slang")
      message(FATAL_ERROR "Missing Slang shader source: ${_src_dir}/${_prog}.slang")
    endif()
    mosaic_add_slang_shader(
      NAME "${_prog}"
      SOURCE "${_src_dir}/${_prog}.slang"
      OUTPUT_DIR "${_out_dir}"
      SLANGC "${_slangc}"
      STAGES vertex fragment
      OUT_FILES_VAR _prog_outputs
    )
    list(APPEND _all_outputs ${_prog_outputs})
  endforeach()

  foreach(_prog IN ITEMS cull skinning cluster_cull hzb_build)
    if(NOT EXISTS "${_src_dir}/${_prog}.slang")
      message(FATAL_ERROR "Missing Slang shader source: ${_src_dir}/${_prog}.slang")
    endif()
    mosaic_add_slang_shader(
      NAME "${_prog}"
      SOURCE "${_src_dir}/${_prog}.slang"
      OUTPUT_DIR "${_out_dir}"
      SLANGC "${_slangc}"
      STAGES compute
      OUT_FILES_VAR _prog_outputs
    )
    list(APPEND _all_outputs ${_prog_outputs})
  endforeach()

  # Early-Z opaque variant of forward_pbr (no alpha-test discard) loaded by ForwardPbrPass.
  mosaic_add_slang_shader(
    NAME forward_pbr_opaque
    SOURCE "${_src_dir}/forward_pbr.slang"
    OUTPUT_DIR "${_out_dir}"
    SLANGC "${_slangc}"
    STAGES fragment
    ENTRY_OVERRIDES fragment:fragmentMainOpaque
    OUT_FILES_VAR _prog_outputs
  )
  list(APPEND _all_outputs ${_prog_outputs})

  # Depth-only alpha-clip variant of depth_velocity (no color output) loaded by DepthVelocityPass.
  mosaic_add_slang_shader(
    NAME depth_velocity_depth_only
    SOURCE "${_src_dir}/depth_velocity.slang"
    OUTPUT_DIR "${_out_dir}"
    SLANGC "${_slangc}"
    STAGES fragment
    ENTRY_OVERRIDES fragment:fragmentMainDepthOnly
    OUT_FILES_VAR _prog_outputs
  )
  list(APPEND _all_outputs ${_prog_outputs})

  mosaic_add_slang_shader(
    NAME forward_pbr_tess
    SOURCE "${_src_dir}/forward_pbr_tess.slang"
    OUTPUT_DIR "${_out_dir}"
    SLANGC "${_slangc}"
    STAGES vertex hull domain
    OUT_FILES_VAR _prog_outputs
  )
  list(APPEND _all_outputs ${_prog_outputs})

  if(_all_outputs)
    add_custom_target(mosaic_slang_shaders ALL DEPENDS ${_all_outputs})
  endif()
endfunction()
