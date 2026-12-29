#pragma once

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include <mosaic/app/runtime_host.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/gfx/font_atlas.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx/staging_uploader.hpp>
#include <mosaic/gfx_2d/renderer_2d_pass.hpp>
#include <mosaic/ui/layout.hpp>
#include <mosaic/ui/style_sheet.hpp>

// The rows of the pause menu, from top to bottom. Left to Restart each show a key.
enum class MenuItem : mosaic::u8 {
  Resume,
  Fullscreen,
  Vsync,
  Language,
  Left,
  Right,
  Up,
  Down,
  Restart,
  Quit,
};
inline constexpr std::size_t kMenuItemCount = 10u;

// The score and the pause menu: widgets in a world of their own, styled by ui/style.json.
class GameUi {
public:
  mosaic::VoidResult Create(mosaic::rhi::RhiDevice &device, const mosaic::Assets &assets,
                            mosaic::rhi::Format target_format);
  void Destroy();

  void SetScore(std::string text);

  void OpenMenu();
  void CloseMenu();
  [[nodiscard]] bool IsMenuOpen() const { return menu_open_; }
  void SetMenuTitle(std::string text);
  void SetMenuText(MenuItem item, std::string text);
  // Call it once per frame; returns the row that was chosen. Keys pressed while the menu is closed
  // or `listening` for a new key are dropped, so that they do not press a button later.
  std::optional<MenuItem> StepMenu(const mosaic::RuntimeFrameState &frame,
                                   mosaic::ui::UINavigation navigate, bool listening);

  void AddToGraph(mosaic::rhi::RhiDevice &device, mosaic::gfx::FrameBuilder &frame);

private:
  mosaic::ecs::World world_;
  mosaic::ui::UIStyleSheet style_;
  mosaic::gfx::FontAtlas font_;
  mosaic::gfx::StagingUploader uploader_;
  mosaic::gfx_2d::Renderer2DPass pass_;

  mosaic::ecs::Entity score_ = mosaic::ecs::InvalidEntity;
  mosaic::ecs::Entity panel_ = mosaic::ecs::InvalidEntity;
  mosaic::ecs::Entity title_ = mosaic::ecs::InvalidEntity;
  std::array<mosaic::ecs::Entity, kMenuItemCount> items_{};
  bool menu_open_ = false;
};
