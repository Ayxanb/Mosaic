include_guard(GLOBAL)

# Mosaic compiler flags — C++23, -fno-exceptions -fno-rtti, strict warnings, zero ENGINE_WITH_* macros.

if(NOT TARGET mosaic_build_config)
  add_library(mosaic_build_config INTERFACE)
  add_library(mosaic::build_config ALIAS mosaic_build_config)
  set_target_properties(mosaic_build_config PROPERTIES EXPORT_NAME build_config)
  install(TARGETS mosaic_build_config EXPORT MosaicTargets)
endif()

target_compile_features(mosaic_build_config INTERFACE cxx_std_23)

target_compile_definitions(mosaic_build_config INTERFACE
  MOSAIC_NO_EXCEPTIONS=1
  MOSAIC_NO_RTTI=1
  $<$<CONFIG:Debug>:MOSAIC_DEBUG=1>
  JSON_NOEXCEPTION=1
  JSON_HAS_FILESYSTEM=0
  JSON_HAS_EXPERIMENTAL_FILESYSTEM=0
)

if(MOSAIC_DETERMINISTIC_FP)
  target_compile_definitions(mosaic_build_config INTERFACE MOSAIC_DETERMINISTIC_FP=1)
endif()

if(WIN32)
  target_compile_definitions(mosaic_build_config INTERFACE NOMINMAX WIN32_LEAN_AND_MEAN)
  target_sources(mosaic_build_config INTERFACE
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_LIST_DIR}/Mosaic.natvis>"
  )
endif()

if(MSVC)
  target_compile_options(mosaic_build_config INTERFACE
    $<BUILD_INTERFACE:/W4>
    $<BUILD_INTERFACE:/WX>
    $<BUILD_INTERFACE:/permissive->
    $<BUILD_INTERFACE:/Zc:__cplusplus>
    $<BUILD_INTERFACE:/Zc:preprocessor>
    $<BUILD_INTERFACE:/utf-8>
    # Cache-line alignas(64) padding triggers C4324 intentionally.
    $<BUILD_INTERFACE:/wd4324>
    $<$<COMPILE_LANGUAGE:CXX>:/EHs-c->
    $<$<COMPILE_LANGUAGE:CXX>:/GR->
  )
  # MSVC warns C4996 on standard getenv/_wgetenv under /WX.
  target_compile_definitions(mosaic_build_config INTERFACE _HAS_EXCEPTIONS=0 _CRT_SECURE_NO_WARNINGS)
  if(MOSAIC_DETERMINISTIC_FP)
    target_compile_options(mosaic_build_config INTERFACE /fp:strict)
  endif()
else()
  target_compile_options(mosaic_build_config INTERFACE
    $<BUILD_INTERFACE:-Wall>
    $<BUILD_INTERFACE:-Wextra>
    $<BUILD_INTERFACE:-Wpedantic>
    $<BUILD_INTERFACE:-Werror>
    $<BUILD_INTERFACE:-Wno-missing-field-initializers>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>
  )
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    include(CheckCXXCompilerFlag)
    check_cxx_compiler_flag("-Werror -Wno-c2y-extensions" MOSAIC_HAS_NO_C2Y_EXTENSIONS)
    if(MOSAIC_HAS_NO_C2Y_EXTENSIONS)
      target_compile_options(mosaic_build_config INTERFACE $<BUILD_INTERFACE:-Wno-c2y-extensions>)
    endif()
  endif()
  if(MOSAIC_DETERMINISTIC_FP)
    target_compile_options(mosaic_build_config INTERFACE
      -fno-fast-math
      -ffp-contract=off
      -frounding-math
    )
  endif()
  target_compile_options(mosaic_build_config INTERFACE
    "$<BUILD_INTERFACE:-ffile-prefix-map=${PROJECT_SOURCE_DIR}=.>")
  if(MINGW AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    # Windows LLVM-MinGW UCRT: DWARF in Debug, CodeView + PDB in RelWithDebInfo/Profile, ThinLTO in Release
    target_compile_options(mosaic_build_config INTERFACE
      $<BUILD_INTERFACE:$<$<CONFIG:RelWithDebInfo>:-g>>
      $<BUILD_INTERFACE:$<$<CONFIG:RelWithDebInfo>:-gcodeview>>
      $<BUILD_INTERFACE:$<$<CONFIG:Release>:-flto=thin>>
    )
    target_link_options(mosaic_build_config INTERFACE
      $<BUILD_INTERFACE:$<$<CONFIG:RelWithDebInfo>:-Wl,--pdb=>>
      $<BUILD_INTERFACE:$<$<CONFIG:Release>:-flto=thin>>
    )
  elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND NOT MINGW)
    # Fat objects keep machine code beside the LTO data, so any ar and any consumer can use them.
    target_compile_options(mosaic_build_config INTERFACE
      $<BUILD_INTERFACE:$<$<CONFIG:Release>:-flto=auto>>
      $<BUILD_INTERFACE:$<$<CONFIG:Release>:-ffat-lto-objects>>
    )
    target_link_options(mosaic_build_config INTERFACE
      $<BUILD_INTERFACE:$<$<CONFIG:Release>:-flto=auto>>
    )
  endif()
endif()

if(MOSAIC_SANITIZE AND NOT MSVC)
  if(MOSAIC_SANITIZE STREQUAL "address,undefined")
    target_compile_options(mosaic_build_config INTERFACE
      $<BUILD_INTERFACE:-O1>
      $<BUILD_INTERFACE:-g>
      $<BUILD_INTERFACE:-fno-omit-frame-pointer>
      $<BUILD_INTERFACE:-fsanitize=address,undefined>
      $<BUILD_INTERFACE:-fno-sanitize-recover=all>
    )
    target_link_options(mosaic_build_config INTERFACE $<BUILD_INTERFACE:-fsanitize=address,undefined>)
  elseif(MOSAIC_SANITIZE STREQUAL "address")
    target_compile_options(mosaic_build_config INTERFACE
      $<BUILD_INTERFACE:-O1>
      $<BUILD_INTERFACE:-g>
      $<BUILD_INTERFACE:-fno-omit-frame-pointer>
      $<BUILD_INTERFACE:-fsanitize=address>
      $<BUILD_INTERFACE:-fno-sanitize-recover=all>
    )
    target_link_options(mosaic_build_config INTERFACE $<BUILD_INTERFACE:-fsanitize=address>)
  elseif(MOSAIC_SANITIZE STREQUAL "undefined")
    target_compile_options(mosaic_build_config INTERFACE
      $<BUILD_INTERFACE:-O1>
      $<BUILD_INTERFACE:-g>
      $<BUILD_INTERFACE:-fno-omit-frame-pointer>
      $<BUILD_INTERFACE:-fsanitize=undefined>
      $<BUILD_INTERFACE:-fno-sanitize-recover=all>
    )
    target_link_options(mosaic_build_config INTERFACE $<BUILD_INTERFACE:-fsanitize=undefined>)
  elseif(MOSAIC_SANITIZE STREQUAL "thread")
    target_compile_options(mosaic_build_config INTERFACE
      $<BUILD_INTERFACE:-O1>
      $<BUILD_INTERFACE:-g>
      $<BUILD_INTERFACE:-fno-omit-frame-pointer>
      $<BUILD_INTERFACE:-fsanitize=thread>
    )
    target_link_options(mosaic_build_config INTERFACE $<BUILD_INTERFACE:-fsanitize=thread>)
  endif()
endif()

# Apply standard Mosaic C++23 / warning / platform settings to a first-party target.
function(mosaic_apply_common_target target)
  target_link_libraries(${target} PRIVATE mosaic_build_config)
  set_target_properties(${target} PROPERTIES
    CXX_STANDARD 23
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
  )
endfunction()

# Apply per-configuration optimization flags to a first-party target.
function(mosaic_apply_config_opt target)
  if(MSVC)
    target_compile_options(${target} PRIVATE
      $<$<CONFIG:Debug>:/Od>
      $<$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>>:/O2>
    )
  else()
    target_compile_options(${target} PRIVATE
      $<$<CONFIG:Debug>:-O0>
    )
    if(NOT MOSAIC_SANITIZE)
      target_compile_options(${target} PRIVATE
        $<$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>>:-O2>
      )
    endif()
  endif()
endfunction()

# Apply optimization and warning suppression to isolated vendored third-party targets.
function(mosaic_apply_vendor_opt target)
  if(MSVC)
    # /O2 conflicts with CMake's default /RTC1 in Debug.
    target_compile_options(${target} PRIVATE $<$<NOT:$<CONFIG:Debug>>:/O2> /w)
  else()
    target_compile_options(${target} PRIVATE -O2 -w "-ffile-prefix-map=${PROJECT_SOURCE_DIR}=.")
    # TSan reports false races against code whose synchronization it cannot see, and the decoders
    # parse untrusted files. UBSan stays off: upstream undefined behavior is not ours to fix.
    if(MOSAIC_SANITIZE STREQUAL "thread")
      target_compile_options(${target} PRIVATE -g -fsanitize=thread)
    elseif(MOSAIC_SANITIZE MATCHES "address")
      target_compile_options(${target} PRIVATE -g -fno-omit-frame-pointer -fsanitize=address)
    endif()
  endif()
endfunction()
