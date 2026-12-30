cmake_minimum_required(VERSION 3.25)
project(consumer LANGUAGES C CXX)

find_package(Mosaic 0.2 CONFIG REQUIRED COMPONENTS standalone ecs assets)

add_executable(consumer main.cpp)
target_link_libraries(consumer PRIVATE mosaic::standalone mosaic::app mosaic::assets mosaic::ecs)
mosaic_add_game_content(consumer PROJECT "${CMAKE_CURRENT_SOURCE_DIR}/project")
