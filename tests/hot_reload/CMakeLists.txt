# End-to-end hot reload: a host executable and a test module built as three
# shared libraries.
include(HotReload)

add_executable(mosaic_hot_reload_tests test_hot_reload.cpp)
mosaic_apply_common_target(mosaic_hot_reload_tests)
mosaic_apply_config_opt(mosaic_hot_reload_tests)
target_link_libraries(mosaic_hot_reload_tests PRIVATE
  mosaic::modules
  mosaic::scene
  vendor::doctest
)
mosaic_enable_hot_reload_host(mosaic_hot_reload_tests
  mosaic_base mosaic_core mosaic_app mosaic_ecs mosaic_serialize)

set(_hot_module_dir "${CMAKE_CURRENT_BINARY_DIR}/modules")
target_compile_definitions(mosaic_hot_reload_tests PRIVATE
  DOCTEST_CONFIG_USE_STD_HEADERS
  DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS
  GLM_ENABLE_EXPERIMENTAL
  "MOSAIC_HOT_MODULE_DIR=\"${_hot_module_dir}\""
  "MOSAIC_HOT_MODULE_SUFFIX=\"${CMAKE_SHARED_MODULE_SUFFIX}\""
)

function(mosaic_add_hot_test_module name version)
  mosaic_add_hot_reload_module(${name} mosaic_hot_reload_tests test_module.cpp)
  set_target_properties(${name} PROPERTIES
    PREFIX ""
    DEBUG_POSTFIX ""
    LIBRARY_OUTPUT_DIRECTORY "$<1:${_hot_module_dir}>"
  )
  target_compile_definitions(${name} PRIVATE MOSAIC_TEST_MODULE_VERSION=${version} ${ARGN})
endfunction()

mosaic_add_hot_test_module(hot_module_v1 1)
mosaic_add_hot_test_module(hot_module_v2 2)
mosaic_add_hot_test_module(hot_module_bad_abi 2 MOSAIC_TEST_BAD_ABI=1)

# The static modules link against the host, so the host cannot depend on them;
# this target builds both sides together.
add_custom_target(mosaic_hot_reload_e2e ALL
  DEPENDS hot_module_v1 hot_module_v2 hot_module_bad_abi)

add_test(NAME mosaic_hot_reload COMMAND mosaic_hot_reload_tests --no-intro --no-version)
