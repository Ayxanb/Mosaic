cmake_minimum_required(VERSION 3.25)
project(consumer LANGUAGES C CXX)

find_package(Mosaic 0.2 CONFIG REQUIRED COMPONENTS gfx_3d)

add_executable(consumer main.cpp)
target_link_libraries(consumer PRIVATE mosaic::gfx_3d)

# A game's own shader, compiled by the SDK's mosaic-cook.
mosaic_add_slang_shader(
  NAME consumer
  SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/shaders/consumer.slang"
  OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/shaders"
  STAGES vertex fragment
  OUT_FILES_VAR shader_outputs
)
add_custom_target(consumer_shaders DEPENDS ${shader_outputs})
add_dependencies(consumer consumer_shaders)
