cmake_minimum_required(VERSION 3.25)
project(consumer LANGUAGES C CXX)

find_package(Mosaic 0.2 CONFIG REQUIRED COMPONENTS core physics)

add_executable(consumer main.cpp)
target_link_libraries(consumer PRIVATE mosaic::core mosaic::physics)
