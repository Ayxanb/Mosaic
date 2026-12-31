cmake_minimum_required(VERSION 3.25)
project(mosaic_starter VERSION 0.2.0 LANGUAGES C CXX)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_BINARY_DIR)
  message(FATAL_ERROR "In-source builds are not supported. Use a separate build directory (e.g. -B build).")
endif()

find_package(Mosaic 0.3 CONFIG REQUIRED COMPONENTS app assets)

add_executable(mosaic_starter src/main.cpp)
target_compile_features(mosaic_starter PRIVATE cxx_std_23)
target_link_libraries(mosaic_starter PRIVATE
  mosaic::app
  mosaic::assets
)

mosaic_add_game_content(mosaic_starter PACKS content/base)
