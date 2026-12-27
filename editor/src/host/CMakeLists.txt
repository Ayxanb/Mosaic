editor_add_library(ui
  SOURCES ui_frame.cpp ui_registry.cpp
  HEADERS editor_services.hpp ui_frame.hpp ui_registry.hpp
  PUBLIC_DEPS mosaic::app mosaic::assets mosaic::gfx mosaic::rhi editor_vendor::imgui)

editor_add_library(host
  SOURCES editor_content.cpp editor_host.cpp editor_options.cpp native_dialogs.cpp
  HEADERS editor_content.hpp editor_host.hpp editor_options.hpp
  PUBLIC_DEPS mosaic::modules
  PRIVATE_DEPS editor::ui editor::core editor::theme editor::shell editor::rhi_imgui
    editor::scene_view editor_vendor::nfd mosaic::app mosaic::assets mosaic::gfx mosaic::platform
    mosaic::rhi)
