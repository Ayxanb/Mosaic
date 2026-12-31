# main.cpp is examples/headless/main.cpp, copied in by scripts/verify_sdk.py; version_check.cpp
# rejects an SDK whose headers and library disagree, and streaming_check.cpp one whose asset
# streaming does not work.
cmake_minimum_required(VERSION 3.25)
project(consumer LANGUAGES C CXX)

find_package(Mosaic 0.3 CONFIG REQUIRED COMPONENTS app assets)

add_executable(consumer main.cpp version_check.cpp streaming_check.cpp)
target_link_libraries(consumer PRIVATE mosaic::app mosaic::assets)
