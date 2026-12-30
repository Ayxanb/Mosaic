cmake_minimum_required(VERSION 3.25)
project(mosaic_game VERSION 0.1.0 LANGUAGES C CXX)

find_package(Mosaic 0.2 CONFIG REQUIRED COMPONENTS app assets ecs gfx_2d gfx_3d input modules physics ui)

add_executable(mosaic_game src/main.cpp src/game_ui.cpp src/gameplay.cpp)
target_compile_features(mosaic_game PRIVATE cxx_std_23)
target_link_libraries(mosaic_game PRIVATE
  mosaic::app
  mosaic::assets
  mosaic::ecs
  mosaic::gfx_2d
  mosaic::gfx_3d
  mosaic::input
  mosaic::modules
  mosaic::physics
  mosaic::ui
)
mosaic_add_game_content(mosaic_game PACKS content/game)
