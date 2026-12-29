cmake_minimum_required(VERSION 3.25)
project(rollball LANGUAGES C CXX)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_BINARY_DIR)
  message(FATAL_ERROR "In-source builds are not supported. Use a preset or separate build directory (e.g. -B build/dev).")
endif()

find_package(Mosaic 0.2 CONFIG REQUIRED)

add_library(game MODULE src/game.cpp)
set_target_properties(game PROPERTIES PREFIX "" SUFFIX "${CMAKE_SHARED_LIBRARY_SUFFIX}")
target_compile_features(game PRIVATE cxx_std_23)
target_compile_options(game PRIVATE
  $<$<CXX_COMPILER_ID:MSVC>:/EHs-c- /GR->
  $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-fno-exceptions -fno-rtti>
)
target_link_libraries(game PRIVATE
  mosaic::app mosaic::ecs mosaic::modules mosaic::platform mosaic::serialize)
