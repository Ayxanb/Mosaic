mosaic_add_module(NAME modules
  SOURCES module.cpp hot_reload.cpp
  PUBLIC_DEPS mosaic::app
  PRIVATE_DEPS mosaic::platform)
