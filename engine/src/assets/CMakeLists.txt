include(deps/Zlib)
include(deps/Meshoptimizer)

set(_assets_private_deps $<BUILD_INTERFACE:vendor::zlib>
    $<BUILD_INTERFACE:vendor::meshoptimizer>
    $<BUILD_INTERFACE:vendor::stb> $<BUILD_INTERFACE:vendor::cgltf>
    $<BUILD_INTERFACE:mosaic_json_internal>)
if(NOT MOSAIC_SHARED_LIBS)
  set(_assets_private_deps vendor::zlib vendor::meshoptimizer
      $<BUILD_INTERFACE:vendor::stb> $<BUILD_INTERFACE:vendor::cgltf>
      $<BUILD_INTERFACE:mosaic_json_internal>)
endif()
set(_assets_compile_defs)
set(_assets_importer_sources)

if(MOSAIC_ENABLE_IMPORTERS)
  include(deps/Assimp)
  if(TARGET vendor::assimp)
    if(MOSAIC_SHARED_LIBS)
      list(APPEND _assets_private_deps $<BUILD_INTERFACE:vendor::assimp>)
    else()
      list(APPEND _assets_private_deps vendor::assimp)
    endif()
    list(APPEND _assets_compile_defs MOSAIC_HAS_ASSIMP=1)
    set(_assets_importer_sources mesh_importer_assimp.cpp)
  endif()
endif()

if(MOSAIC_ENABLE_FILE_WATCHER)
  list(APPEND _assets_compile_defs MOSAIC_HAS_FILE_WATCHER=1)
endif()

mosaic_add_module(
  NAME assets
  PUBLIC_HEADERS
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/assets/asset_cache.hpp"
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/assets/assets.hpp"
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/assets/async_asset_loader.hpp"
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/assets/mesh_component.hpp"
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/assets/mesh_loader.hpp"
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/assets/mesh_lods.hpp"
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/assets/pack_manifest.hpp"
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/assets/procedural_mesh.hpp"
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/assets/skeleton.hpp"
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/assets/text_table.hpp"
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/assets/texture_loader.hpp"
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/assets/zip_pack.hpp"
  SOURCES
    zip_pack.cpp
    pack_manifest.cpp
    assets.cpp
    async_asset_loader.cpp
    mesh_loader.cpp
    mesh_loader_gltf.cpp
    mesh_lods.cpp
    ${_assets_importer_sources}
    procedural_mesh.cpp
    text_table.cpp
    texture_loader.cpp
  PUBLIC_DEPS
    mosaic::platform
    mosaic::core
    mosaic::modules
    mosaic::math
  PRIVATE_DEPS
    ${_assets_private_deps}
  COMPILE_DEFS
    ${_assets_compile_defs}
)

# Assimp runs entirely inside this private exception boundary.
if(_assets_importer_sources)
  if(MSVC)
    set_property(SOURCE ${_assets_importer_sources} APPEND PROPERTY COMPILE_OPTIONS /EHsc /U_HAS_EXCEPTIONS /UMOSAIC_NO_EXCEPTIONS)
  else()
    set_property(SOURCE ${_assets_importer_sources} APPEND PROPERTY COMPILE_OPTIONS -fexceptions -UMOSAIC_NO_EXCEPTIONS)
  endif()
endif()
