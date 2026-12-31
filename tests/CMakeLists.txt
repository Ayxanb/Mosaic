find_package(Python3 REQUIRED COMPONENTS Interpreter)

# Test sources are grouped by module. All groups link into the one mosaic_tests executable, and
# each group is one CTest entry that selects its files with doctest's --source-file filter.
function(mosaic_add_test_sources group)
  target_sources(mosaic_tests PRIVATE ${ARGN})
  set_property(GLOBAL APPEND PROPERTY MOSAIC_TEST_GROUPS "${group}")
  set_property(GLOBAL APPEND PROPERTY MOSAIC_TEST_GROUP_${group} ${ARGN})
endfunction()

add_executable(mosaic_tests main.cpp)
target_include_directories(mosaic_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

# Naked spine (base, platform, core, spatial, modules, assets, app)
mosaic_add_test_sources(core
  core/test_allocators.cpp
  core/test_crash_reporter.cpp
  core/test_curve.cpp
  core/test_inplace_function.cpp
  core/test_jobsystem_chase_lev.cpp
  core/test_jobsystem_frame_alloc.cpp
  core/test_json_reflect.cpp
  core/test_logging.cpp
  core/test_simd.cpp
  core/test_spatial_3d.cpp
  core/test_version.cpp
  core/test_worker_lifetimes.cpp
)
mosaic_add_test_sources(platform
  core/test_events.cpp
  core/test_file_watcher.cpp
  core/test_platform_fs.cpp
  core/test_platform_ime_and_raw_input.cpp
  core/test_process.cpp
)
mosaic_add_test_sources(app
  app/test_app_and_modules.cpp
  app/test_audit_regressions.cpp
  app/test_runtime_host.cpp
)
mosaic_add_test_sources(assets
  assets/test_asset_cache.cpp
  assets/test_async_assets.cpp
  assets/test_loaders_and_cook.cpp
  assets/test_mesh_clip_import.cpp
  assets/test_mesh_gltf.cpp
  assets/test_text_table.cpp
)

target_compile_features(mosaic_tests PRIVATE cxx_std_23)
target_compile_definitions(mosaic_tests PRIVATE
  DOCTEST_CONFIG_USE_STD_HEADERS # MSVC prints a string_view only with <ostream>
  DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS
  GLM_ENABLE_EXPERIMENTAL
  "MOSAIC_TEST_CMAKE=\"${CMAKE_COMMAND}\""
)
target_link_libraries(mosaic_tests PRIVATE
  mosaic::app
  mosaic::modules
  mosaic::assets
  mosaic::core
  mosaic::platform
  mosaic::spatial
  mosaic::build_config
  vendor::doctest
)

if(TARGET mosaic_cook_core)
  mosaic_add_test_sources(cook assets/test_mosaic_cook.cpp)
  target_link_libraries(mosaic_tests PRIVATE mosaic_cook_core)
  add_dependencies(mosaic_tests mosaic_cook)
  target_compile_definitions(mosaic_tests PRIVATE
    "MOSAIC_TEST_COOK_EXECUTABLE=\"$<TARGET_FILE:mosaic_cook>\"")
endif()

if(MOSAIC_ENABLE_ECS)
  mosaic_add_test_sources(ecs
    ecs/test_component_registry.cpp
    ecs/test_ecs_archetype.cpp
    ecs/test_ecs_change_detection.cpp
    ecs/test_ecs_query.cpp
    ecs/test_ecs_relations.cpp
    ecs/test_ecs_runtime.cpp
    ecs/test_ecs_world.cpp
    ecs/test_entity_registry.cpp
    ecs/test_event_queue.cpp
    ecs/test_core_hardening.cpp
    ecs/test_reflect_codec.cpp
    ecs/test_reflect_enum.cpp
    ecs/test_resource_context.cpp
    ecs/test_resource_scheduler.cpp
    ecs/test_scheduler_dag.cpp
    ecs/test_scheduler_graph.cpp
    ecs/test_scheduler_modules.cpp
    ecs/test_world_hierarchy.cpp
  )
  target_link_libraries(mosaic_tests PRIVATE
    mosaic::ecs
    mosaic::serialize
  )
  target_compile_definitions(mosaic_tests PRIVATE MOSAIC_ENABLE_ECS=1)
else()
  target_compile_definitions(mosaic_tests PRIVATE MOSAIC_ENABLE_ECS=0)
endif()

if(MOSAIC_ENABLE_SCENE)
  mosaic_add_test_sources(scene
    ecs/test_assets_and_scene.cpp
    ecs/test_world_serializer.cpp
    ecs/test_prefab.cpp
    ecs/test_hot_reload_binding.cpp
  )
  target_link_libraries(mosaic_tests PRIVATE
    mosaic::scene
  )
endif()

if(MOSAIC_ENABLE_GFX)
  mosaic_add_test_sources(gfx
    gfx/test_cli_and_renderdoc.cpp
    gfx/test_font_atlas_and_text.cpp
    gfx/test_frame_capture.cpp
    gfx/test_frame_graph.cpp
    gfx/test_render_context.cpp
    gfx/test_shader_hot_reload.cpp
    gfx/test_shader_pipeline.cpp
    gfx/test_windows.cpp
  )
  target_link_libraries(mosaic_tests PRIVATE mosaic::gfx)
  target_compile_definitions(mosaic_tests PRIVATE MOSAIC_ENABLE_GFX=1)
  if(MOSAIC_ENABLE_FILE_WATCHER)
    target_compile_definitions(mosaic_tests PRIVATE MOSAIC_HAS_FILE_WATCHER=1)
  endif()
endif()

if(MOSAIC_ENABLE_GFX_3D)
  mosaic_add_test_sources(gfx_3d
    gfx/test_gpu_scene.cpp
    gfx/test_render_passes.cpp
    gfx/test_clustered_lighting.cpp
    gfx/test_ssao_pass.cpp
    gfx/test_pass_contract.cpp
    gfx/test_forward_3d_pipeline.cpp
    gfx/test_ecs_render_sync.cpp
    gfx/test_mesh_assets.cpp
    gfx/test_world_passes.cpp
  )
  if(MOSAIC_ENABLE_SCENE)
    mosaic_add_test_sources(gfx_3d gfx/test_engine_limits.cpp)
  endif()
  target_link_libraries(mosaic_tests PRIVATE
    mosaic::gfx_3d
  )
endif()

if(MOSAIC_ENABLE_UI AND TARGET mosaic::ui)
  mosaic_add_test_sources(ui
    ui/test_app_view.cpp
    ui/test_ui_system.cpp
  )
  target_link_libraries(mosaic_tests PRIVATE mosaic::ui)
  target_compile_definitions(mosaic_tests PRIVATE MOSAIC_ENABLE_UI=1)
endif()

if(MOSAIC_ENABLE_GFX_2D AND TARGET mosaic::gfx_2d)
  mosaic_add_test_sources(gfx_2d
    gfx/test_gfx_2d.cpp
    gfx/test_renderer_2d_pass.cpp
    gfx/test_scene_2d_assets.cpp
  )
  target_link_libraries(mosaic_tests PRIVATE mosaic::gfx_2d)
endif()

if(TARGET mosaic_slang_shaders)
  add_dependencies(mosaic_tests mosaic_slang_shaders)
  target_compile_definitions(mosaic_tests PRIVATE MOSAIC_TEST_HAS_SHADERS=1)
endif()

# Renders for scripts/golden_frames.py, which compares with tests/golden.
if(MOSAIC_ENABLE_GFX_3D AND MOSAIC_ENABLE_GFX_2D AND TARGET mosaic::gfx_2d)
  mosaic_add_test_sources(golden
    gfx/test_golden_frames.cpp
  )
  mosaic_add_test_sources(vulkan_passes
    gfx/test_vulkan_passes.cpp
  )
  if(MOSAIC_ENABLE_ANIM_GFX)
    target_compile_definitions(mosaic_tests PRIVATE MOSAIC_VULKAN_PASSES_HAS_ANIM_GFX=1)
  endif()
endif()

if(MOSAIC_ENABLE_STANDALONE)
  mosaic_add_test_sources(standalone
    standalone/test_standalone.cpp
  )
  target_link_libraries(mosaic_tests PRIVATE mosaic::standalone)
endif()

if(MOSAIC_ENABLE_ANIM_GFX)
  mosaic_add_test_sources(anim_gfx
    gfx/test_anim_gfx.cpp
  )
  target_link_libraries(mosaic_tests PRIVATE mosaic::anim_gfx)
endif()

# __FILE__ is relative to the source tree in some builds.
target_compile_definitions(mosaic_tests PRIVATE
  "MOSAIC_TEST_SOURCE_ROOT=\"${PROJECT_SOURCE_DIR}\"")
file(COPY fixtures DESTINATION "${PROJECT_BINARY_DIR}/bin")
if(MOSAIC_ENABLE_RHI)
  mosaic_add_test_sources(rhi
    gfx/test_rhi_features.cpp
    gfx/test_rhi_retirement.cpp
    gfx/test_rhi_tessellation.cpp
    gfx/test_swapchains.cpp
  )
  mosaic_add_test_sources(rhi_smoke gfx/test_rhi_smoke.cpp)
  target_link_libraries(mosaic_tests PRIVATE
    mosaic::rhi
  )
  string(TOUPPER "${MOSAIC_RHI_BACKEND}" _backend)
  target_compile_definitions(mosaic_tests PRIVATE MOSAIC_RHI_IS_${_backend}=1)
endif()

if(MOSAIC_ENABLE_PHYSICS)
  target_link_libraries(mosaic_tests PRIVATE
    mosaic::physics
  )
  target_compile_definitions(mosaic_tests PRIVATE MOSAIC_ENABLE_PHYSICS=1)
endif()

if(MOSAIC_ENABLE_AUDIO)
  mosaic_add_test_sources(audio
    sim/test_audio_async_stream.cpp
  )
  target_link_libraries(mosaic_tests PRIVATE
    mosaic::audio
  )
  target_compile_definitions(mosaic_tests PRIVATE MOSAIC_ENABLE_AUDIO=1)
endif()

if(MOSAIC_ENABLE_PHYSICS OR MOSAIC_ENABLE_AUDIO)
  mosaic_add_test_sources(integration
    integration/test_physics_audio_modules.cpp
  )
endif()
if(MOSAIC_ENABLE_PHYSICS)
  mosaic_add_test_sources(physics
    sim/test_physics_gameplay.cpp
    sim/test_physics_joints.cpp
  )
endif()

if(MOSAIC_ENABLE_PHYSICS AND MOSAIC_ENABLE_AUDIO)
  mosaic_add_test_sources(integration
    integration/test_module_autowiring.cpp
  )
endif()

if(MOSAIC_ENABLE_STATS)
  mosaic_add_test_sources(stats
    core/test_frame_stats.cpp
  )
  target_link_libraries(mosaic_tests PRIVATE
    mosaic::stats
  )
endif()

if(MOSAIC_ENABLE_INPUT)
  mosaic_add_test_sources(input
    app/test_input_actions.cpp
    app/test_input_module.cpp
  )
  target_link_libraries(mosaic_tests PRIVATE
    mosaic::input
  )
  target_compile_definitions(mosaic_tests PRIVATE MOSAIC_ENABLE_INPUT=1)
else()
  target_compile_definitions(mosaic_tests PRIVATE MOSAIC_ENABLE_INPUT=0)
endif()

if(MOSAIC_ENABLE_ANIMATION)
  mosaic_add_test_sources(animation
    sim/test_anim_graph.cpp
    sim/test_animation_ik_montage.cpp
    sim/test_foot_placement.cpp
    sim/test_inertialization.cpp
    sim/test_layers_ik.cpp
    sim/test_locomotion_ik.cpp
    sim/test_pose.cpp
    sim/test_root_motion.cpp
    sim/test_state_machine.cpp
  )
  target_link_libraries(mosaic_tests PRIVATE
    mosaic::animation
  )
endif()

if(MOSAIC_ENABLE_ANIM_PHYSICS)
  mosaic_add_test_sources(anim_physics
    sim/test_ground_query.cpp
    sim/test_ragdoll.cpp
  )
  target_link_libraries(mosaic_tests PRIVATE
    mosaic::anim_physics
  )
  target_compile_definitions(mosaic_tests PRIVATE MOSAIC_ENABLE_ANIM_PHYSICS=1)
endif()

if(MOSAIC_ENABLE_AI AND MOSAIC_ENABLE_PHYSICS)
  mosaic_add_test_sources(fps_sample integration/test_fps_sample_content.cpp)
  target_sources(mosaic_tests PRIVATE ../examples/fps_sample/src/fps_sentinels.cpp)
endif()

if(MOSAIC_ENABLE_AI)
  mosaic_add_test_sources(ai
    sim/test_ai_stress.cpp
    sim/test_ai_local_avoidance.cpp
    sim/test_ai_tiled_navmesh.cpp
    sim/test_behavior_tree.cpp
    sim/test_navmesh.cpp
  )
  target_link_libraries(mosaic_tests PRIVATE
    mosaic::ai
  )
endif()

get_property(_mosaic_shared_libs_supported GLOBAL PROPERTY TARGET_SUPPORTS_SHARED_LIBS)
if(MOSAIC_ENABLE_SCENE AND _mosaic_shared_libs_supported)
  add_subdirectory(hot_reload)
else()
  message(STATUS "Mosaic: hot-reload end-to-end test skipped (needs scene and shared module "
                 "support)")
endif()

# One entry per group, plus a check that every test case belongs to exactly one of them.
get_property(_mosaic_test_groups GLOBAL PROPERTY MOSAIC_TEST_GROUPS)
list(REMOVE_DUPLICATES _mosaic_test_groups)
set(_mosaic_grouped_files "")
set(_mosaic_coverage_args "")
foreach(_group IN LISTS _mosaic_test_groups)
  get_property(_files GLOBAL PROPERTY MOSAIC_TEST_GROUP_${_group})
  set(_patterns "")
  foreach(_file IN LISTS _files)
    # Match by basename so filters work with both POSIX '/' and MSVC '\\' __FILE__ paths.
    get_filename_component(_base "${_file}" NAME)
    if(_base IN_LIST _mosaic_grouped_files)
      message(FATAL_ERROR "${_base} is in more than one test group")
    endif()
    list(APPEND _mosaic_grouped_files "${_base}")
    list(APPEND _patterns "*${_base}")
  endforeach()
  list(JOIN _patterns "," _filter)
  # mosaic_rhi_smoke keeps its own name so that a driver can be probed on its own.
  if(_group STREQUAL "rhi_smoke")
    set(_test_name mosaic_rhi_smoke)
  else()
    set(_test_name mosaic_unit_${_group})
  endif()
  if(_group STREQUAL "golden")
    set(_test_name mosaic_golden_frames)
    add_test(NAME ${_test_name}
      COMMAND Python3::Interpreter "${PROJECT_SOURCE_DIR}/scripts/golden_frames.py"
        --tests "$<TARGET_FILE:mosaic_tests>" --output "${CMAKE_CURRENT_BINARY_DIR}/golden-output")
    set_tests_properties(${_test_name} PROPERTIES SKIP_RETURN_CODE 77
      ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1")
  else()
    add_test(NAME ${_test_name}
      COMMAND mosaic_tests --no-intro --no-version "--source-file=${_filter}")
  endif()
  set_tests_properties(${_test_name} PROPERTIES LABELS "unit")
  list(APPEND _mosaic_coverage_args --group "${_group}=${_filter}")
endforeach()

add_test(NAME mosaic_unit_coverage
  COMMAND Python3::Interpreter "${PROJECT_SOURCE_DIR}/scripts/check_test_coverage.py"
    "$<TARGET_FILE:mosaic_tests>" ${_mosaic_coverage_args})
set_tests_properties(mosaic_unit_coverage PROPERTIES
  LABELS "unit"
  ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1")

option(MOSAIC_BUILD_BENCHMARKS "Build performance benchmark suite (mosaic_bench)" OFF)
if(MOSAIC_BUILD_BENCHMARKS AND TARGET mosaic::scene)
  add_executable(mosaic_bench
    main.cpp
    bench/test_perf_bench.cpp
  )
  target_include_directories(mosaic_bench PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
  target_compile_features(mosaic_bench PRIVATE cxx_std_23)
  target_compile_definitions(mosaic_bench PRIVATE
    DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS
    GLM_ENABLE_EXPERIMENTAL
    MOSAIC_ENABLE_ECS=1
  )
  target_link_libraries(mosaic_bench PRIVATE
    mosaic::scene
    mosaic::serialize
    mosaic::ecs
    mosaic::core
    mosaic::platform
    mosaic::build_config
    vendor::doctest
  )
  add_test(NAME mosaic_benchmarks COMMAND mosaic_bench --no-intro --no-version)
  set_tests_properties(mosaic_benchmarks PROPERTIES LABELS "benchmark")
endif()

# Standalone smoke-test driver for libFuzzer harnesses (portable across GCC, Clang, and MSVC).
set(_mosaic_fuzz_driver "${CMAKE_CURRENT_SOURCE_DIR}/fuzz/fuzz_smoke_main.cpp")

# Each harness always builds as a smoke test; MOSAIC_BUILD_LIBFUZZERS adds a libFuzzer binary.
function(mosaic_add_fuzzer name)
  set(_smoke mosaic_fuzz_${name}_smoke)
  add_executable(${_smoke} "fuzz/fuzz_${name}.cpp" "${_mosaic_fuzz_driver}")
  set(_targets ${_smoke})
  set(_corpus_dir "${CMAKE_CURRENT_SOURCE_DIR}/fuzz/corpus/${name}")
  if(IS_DIRECTORY "${_corpus_dir}")
    add_test(NAME ${_smoke} COMMAND ${_smoke} "${_corpus_dir}")
  else()
    add_test(NAME ${_smoke} COMMAND ${_smoke})
  endif()
  set_tests_properties(${_smoke} PROPERTIES LABELS "fuzz" TIMEOUT 120)
  if(MOSAIC_BUILD_LIBFUZZERS)
    set(_fuzzer mosaic_fuzz_${name})
    add_executable(${_fuzzer} "fuzz/fuzz_${name}.cpp")
    target_compile_definitions(${_fuzzer} PRIVATE FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
    target_link_options(${_fuzzer} PRIVATE -fsanitize=fuzzer)
    list(APPEND _targets ${_fuzzer})
  endif()
  foreach(_target IN LISTS _targets)
    mosaic_apply_common_target(${_target})
    mosaic_apply_config_opt(${_target})
    target_link_libraries(${_target} PRIVATE ${ARGN})
  endforeach()
endfunction()

mosaic_add_fuzzer(pack_manifest mosaic::assets mosaic::core mosaic::platform)
mosaic_add_fuzzer(pack_zip mosaic::assets mosaic::core mosaic::platform)
mosaic_add_fuzzer(rfc7396_patch mosaic::assets mosaic::core mosaic::platform)
mosaic_add_fuzzer(gltf mosaic::assets mosaic::core mosaic::platform)
mosaic_add_fuzzer(ktx2 mosaic::assets mosaic::core mosaic::platform)
mosaic_add_fuzzer(texture mosaic::assets mosaic::core mosaic::platform)
mosaic_add_fuzzer(text_table mosaic::assets mosaic::core mosaic::platform)
mosaic_add_fuzzer(settings mosaic::core mosaic::platform)
if(TARGET mosaic::audio)
  foreach(_settings_target IN ITEMS mosaic_fuzz_settings_smoke mosaic_fuzz_settings)
    if(TARGET ${_settings_target})
      target_link_libraries(${_settings_target} PRIVATE mosaic::audio)
      target_compile_definitions(${_settings_target} PRIVATE MOSAIC_FUZZ_HAS_AUDIO=1)
    endif()
  endforeach()
endif()
if(TARGET mosaic_cook_core)
  # The cooker's KTX2 writer provides block-compressed, mipmapped seeds.
  foreach(_ktx2_target IN ITEMS mosaic_fuzz_ktx2_smoke mosaic_fuzz_ktx2)
    if(TARGET ${_ktx2_target})
      target_link_libraries(${_ktx2_target} PRIVATE mosaic_cook_core)
      target_compile_definitions(${_ktx2_target} PRIVATE MOSAIC_FUZZ_HAS_COOK=1)
    endif()
  endforeach()
  mosaic_add_fuzzer(spirv_reflect mosaic_cook_core mosaic::core mosaic::platform)
  mosaic_add_fuzzer(depfile mosaic_cook_core mosaic::core mosaic::platform)
endif()
if(MOSAIC_ENABLE_ECS AND MOSAIC_ENABLE_SCENE)
  mosaic_add_fuzzer(world_binary
    mosaic::assets mosaic::core mosaic::platform mosaic::ecs mosaic::scene mosaic::serialize)
  mosaic_add_fuzzer(scene_json
    mosaic::core mosaic::platform mosaic::ecs mosaic::scene mosaic::serialize)
  mosaic_add_fuzzer(prefab
    mosaic::core mosaic::platform mosaic::ecs mosaic::scene mosaic::serialize)
endif()
if(MOSAIC_ENABLE_IMPORTERS AND TARGET vendor::assimp)
  mosaic_add_fuzzer(assimp_mesh mosaic::assets mosaic::core mosaic::platform)
endif()
if(MOSAIC_ENABLE_AUDIO)
  mosaic_add_fuzzer(audio mosaic::audio mosaic::assets mosaic::core mosaic::platform)
endif()
if(MOSAIC_ENABLE_ANIMATION)
  mosaic_add_fuzzer(anim_graph mosaic::animation mosaic::assets mosaic::core mosaic::platform)
endif()
if(TARGET mosaic::input)
  mosaic_add_fuzzer(input_bindings mosaic::input mosaic::core mosaic::platform)
endif()
if(TARGET mosaic::ui)
  mosaic_add_fuzzer(style_sheet mosaic::ui mosaic::ecs mosaic::core mosaic::platform)
endif()
if(TARGET mosaic::gfx)
  mosaic_add_fuzzer(font mosaic::gfx mosaic::rhi mosaic::core mosaic::platform)
  mosaic_add_fuzzer(shader_sidecar
    mosaic::gfx mosaic::rhi mosaic::assets mosaic::core mosaic::platform)
endif()
if(TARGET mosaic::gfx_3d)
  mosaic_add_fuzzer(material mosaic::gfx_3d mosaic::core mosaic::platform)
endif()
