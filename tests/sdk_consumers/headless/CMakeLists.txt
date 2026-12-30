# main.cpp is examples/headless/main.cpp, copied in by scripts/verify_sdk.py; version_check.cpp
# rejects an SDK whose headers and library disagree, and streaming_check.cpp one that does not load
# assets and scenes in the background.
cmake_minimum_required(VERSION 3.25)
project(consumer LANGUAGES C CXX)

find_package(Mosaic 0.2 CONFIG REQUIRED COMPONENTS app assets scene)

add_executable(consumer main.cpp version_check.cpp streaming_check.cpp)
target_link_libraries(consumer PRIVATE mosaic::app mosaic::assets mosaic::scene)
