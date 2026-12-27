mosaic_add_module(NAME app
  SOURCES schedule.cpp app.cpp runtime_host.cpp
  PUBLIC_DEPS mosaic::core)
