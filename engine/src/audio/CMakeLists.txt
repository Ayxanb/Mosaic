set(MOSAIC_AUDIO_PRIV_DEPS mosaic::serialize)
if(MOSAIC_SHARED_LIBS)
  list(APPEND MOSAIC_AUDIO_PRIV_DEPS $<BUILD_INTERFACE:vendor::miniaudio>)
else()
  list(APPEND MOSAIC_AUDIO_PRIV_DEPS vendor::miniaudio)
endif()
if(TARGET mosaic::assets)
  list(APPEND MOSAIC_AUDIO_PRIV_DEPS mosaic::assets)
endif()
if(TARGET mosaic::app)
  list(APPEND MOSAIC_AUDIO_PRIV_DEPS mosaic::app)
endif()
if(TARGET mosaic::modules)
  list(APPEND MOSAIC_AUDIO_PRIV_DEPS mosaic::modules)
endif()

mosaic_add_module(
  NAME audio
  SOURCES
    audio_runtime.cpp
    audio_settings_persist.cpp
    audio_system.cpp
    module.cpp
  PUBLIC_DEPS mosaic::ecs mosaic::assets
  PRIVATE_DEPS ${MOSAIC_AUDIO_PRIV_DEPS}
)
