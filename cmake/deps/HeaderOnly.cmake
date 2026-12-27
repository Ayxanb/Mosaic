include_guard(GLOBAL)

# INSTALL_HEADER_DIR is only for vendors that public headers include: their headers ship with the
# SDK and their target is exported. Every other header vendor is a build detail, so consumers of
# one link it as $<BUILD_INTERFACE:vendor::name>.
function(mosaic_add_header_vendor alias_name include_dir)
  set(one_value_args INSTALL_HEADER_DIR)
  cmake_parse_arguments(PARSE_ARGV 2 HV "" "${one_value_args}" "")

  string(REPLACE "::" "_" target_name "${alias_name}")
  if(NOT TARGET ${target_name})
    add_library(${target_name} INTERFACE)
    add_library(${alias_name} ALIAS ${target_name})
    target_include_directories(${target_name} SYSTEM INTERFACE "$<BUILD_INTERFACE:${include_dir}>")
    if(HV_INSTALL_HEADER_DIR)
      target_include_directories(${target_name} SYSTEM INTERFACE
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/mosaic/vendor>")
      install(DIRECTORY "${HV_INSTALL_HEADER_DIR}"
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/mosaic/vendor"
        PATTERN "CMakeLists.txt" EXCLUDE
      )
      install(TARGETS ${target_name} EXPORT MosaicTargets)
    endif()
  endif()
endfunction()

mosaic_add_header_vendor(vendor::glm         "${MOSAIC_ENGINE_ROOT}/vendor/glm"
  INSTALL_HEADER_DIR "${MOSAIC_ENGINE_ROOT}/vendor/glm/glm")
mosaic_add_header_vendor(vendor::nlohmann    "${MOSAIC_ENGINE_ROOT}/vendor/nlohmann/include")
# cgltf v1.15 (github.com/jkuhlmann/cgltf, MIT).
mosaic_add_header_vendor(vendor::cgltf       "${MOSAIC_ENGINE_ROOT}/vendor/cgltf")
mosaic_add_header_vendor(vendor::stb         "${MOSAIC_ENGINE_ROOT}/vendor/stb/include")
mosaic_add_header_vendor(vendor::vma         "${MOSAIC_ENGINE_ROOT}/vendor/vma/include")
mosaic_add_header_vendor(vendor::bc_compress "${MOSAIC_ENGINE_ROOT}/vendor/bc_compress")
mosaic_add_header_vendor(vendor::doctest     "${MOSAIC_ENGINE_ROOT}/vendor/doctest")
