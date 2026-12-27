include(HotReload)

add_executable(mosaic_dedicated_server src/main.cpp)
mosaic_apply_common_target(mosaic_dedicated_server)
mosaic_apply_config_opt(mosaic_dedicated_server)
target_link_libraries(mosaic_dedicated_server PRIVATE
  mosaic::app
  mosaic::assets
  mosaic::scene
  mosaic::spatial
)
mosaic_enable_hot_reload_host(mosaic_dedicated_server
  mosaic_base mosaic_core mosaic_app mosaic_ecs mosaic_serialize)

mosaic_add_hot_reload_module(mosaic_server_rules mosaic_dedicated_server src/rules.cpp)
set_target_properties(mosaic_server_rules PROPERTIES PREFIX "" DEBUG_POSTFIX "")
# The static module links against the host, so the host cannot depend on it.
add_custom_target(mosaic_dedicated_server_all ALL DEPENDS mosaic_server_rules)

foreach(_file IN ITEMS pack.json server.json zones/core.zone zones/outskirts.zone)
  configure_file("content/${_file}"
    "${PROJECT_BINARY_DIR}/bin/content/dedicated_server/${_file}" COPYONLY)
endforeach()
