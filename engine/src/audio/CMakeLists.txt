include(deps/Miniaudio)

set(MOSAIC_AUDIO_PRIV_DEPS mosaic::serialize)
if(MOSAIC_SHARED_LIBS)
  list(APPEND MOSAIC_AUDIO_PRIV_DEPS $<BUILD_INTERFACE:vendor::miniaudio>)
else()
  list(APPEND MOSAIC_AUDIO_PRIV_DEPS vendor::miniaudio)
endif()

mosaic_add_module(
  NAME audio
  SOURCES
    audio_runtime.cpp
    audio_settings_persist.cpp
    audio_system.cpp
    module.cpp
  PUBLIC_DEPS mosaic::ecs mosaic::assets
  PRIVATE_DEPS mosaic::app mosaic::modules ${MOSAIC_AUDIO_PRIV_DEPS}
)
