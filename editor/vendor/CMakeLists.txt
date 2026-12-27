# Pinned third-party sources, see README.md. No target here links the first-party flags.
function(editor_add_vendor_library name)
  add_library(editor_vendor_${name} STATIC ${ARGN})
  add_library(editor_vendor::${name} ALIAS editor_vendor_${name})
  target_compile_features(editor_vendor_${name} PUBLIC cxx_std_23)
  target_compile_options(editor_vendor_${name} PRIVATE
    -w
    -O2
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>
  )
endfunction()

editor_add_vendor_library(freetype
  freetype/src/autofit/autofit.c
  freetype/src/base/ftbase.c
  freetype/src/base/ftbbox.c
  freetype/src/base/ftbitmap.c
  freetype/src/base/ftdebug.c
  freetype/src/base/ftglyph.c
  freetype/src/base/ftinit.c
  freetype/src/base/ftmm.c
  freetype/src/base/ftsynth.c
  freetype/src/base/ftsystem.c
  freetype/src/cff/cff.c
  freetype/src/psaux/psaux.c
  freetype/src/pshinter/pshinter.c
  freetype/src/psnames/psnames.c
  freetype/src/raster/raster.c
  freetype/src/sfnt/sfnt.c
  freetype/src/smooth/smooth.c
  freetype/src/truetype/truetype.c
)
target_include_directories(editor_vendor_freetype SYSTEM
  PUBLIC freetype/include
  PRIVATE freetype_config
)
target_compile_definitions(editor_vendor_freetype PRIVATE
  FT2_BUILD_LIBRARY
  "FT_CONFIG_OPTIONS_H=<editor_ftoption.h>"
  "FT_CONFIG_MODULES_H=<editor_ftmodule.h>"
)

editor_add_vendor_library(imgui
  imgui/imgui.cpp
  imgui/imgui_demo.cpp
  imgui/imgui_draw.cpp
  imgui/imgui_tables.cpp
  imgui/imgui_widgets.cpp
  imgui/misc/cpp/imgui_stdlib.cpp
  imgui/misc/freetype/imgui_freetype.cpp
)
target_include_directories(editor_vendor_imgui SYSTEM PUBLIC
  imgui
  imgui/misc/cpp
  imgui/misc/freetype
  imgui_config
)
target_compile_definitions(editor_vendor_imgui PUBLIC
  IMGUI_ENABLE_FREETYPE
  "IMGUI_USER_CONFIG=\"editor_imconfig.h\""
)
target_link_libraries(editor_vendor_imgui PRIVATE editor_vendor::freetype)

editor_add_vendor_library(imguizmo imguizmo/ImGuizmo.cpp)
target_include_directories(editor_vendor_imguizmo SYSTEM PUBLIC imguizmo)
target_link_libraries(editor_vendor_imguizmo PUBLIC editor_vendor::imgui)

editor_add_vendor_library(imnodes imnodes/imnodes.cpp)
target_include_directories(editor_vendor_imnodes SYSTEM PUBLIC imnodes)
target_link_libraries(editor_vendor_imnodes PUBLIC editor_vendor::imgui)

editor_add_vendor_library(implot
  implot/implot.cpp
  implot/implot_demo.cpp
  implot/implot_items.cpp
)
target_include_directories(editor_vendor_implot SYSTEM PUBLIC implot)
target_link_libraries(editor_vendor_implot PUBLIC editor_vendor::imgui)

# The Win32 dialogs on Windows, the desktop portal (D-Bus) elsewhere.
if(WIN32)
  editor_add_vendor_library(nfd nfd/src/nfd_win.cpp)
  target_link_libraries(editor_vendor_nfd PRIVATE ole32 uuid shell32)
else()
  find_package(PkgConfig REQUIRED)
  find_package(Threads REQUIRED)
  pkg_check_modules(DBUS REQUIRED IMPORTED_TARGET dbus-1)
  editor_add_vendor_library(nfd nfd/src/nfd_portal.cpp)
  target_link_libraries(editor_vendor_nfd PRIVATE PkgConfig::DBUS Threads::Threads)
endif()
target_include_directories(editor_vendor_nfd SYSTEM PUBLIC nfd/src/include)

add_library(editor_vendor_icons INTERFACE)
add_library(editor_vendor::icons ALIAS editor_vendor_icons)
target_include_directories(editor_vendor_icons SYSTEM INTERFACE icons)

# doctest is header-only; its main is compiled by tests/.
add_library(editor_vendor_doctest INTERFACE)
add_library(editor_vendor::doctest ALIAS editor_vendor_doctest)
target_include_directories(editor_vendor_doctest SYSTEM INTERFACE doctest)
target_compile_definitions(editor_vendor_doctest INTERFACE
  DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS
)
