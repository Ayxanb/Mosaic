#include "game_ui.hpp"

#include <utility>

#include <mosaic/platform/input.hpp>
#include <mosaic/ui/components.hpp>

using namespace mosaic;

VoidResult GameUi::Create(rhi::RhiDevice &device, const Assets &assets, rhi::Format target_format) {
  MOSAIC_TRY_ASSIGN(const auto style, assets.ResolvePatchedJson("ui/style.json"));
  MOSAIC_TRY(style_.LoadJson(style.value.Dump()));
  MOSAIC_TRY_ASSIGN(const auto font, assets.ReadBytes("fonts/Inter-Regular.ttf"));
  MOSAIC_TRY_ASSIGN(font_, gfx::FontAtlas::CreateFromTtfMemory(font));
  MOSAIC_TRY_ASSIGN(uploader_, gfx::StagingUploader::Create(device));
  MOSAIC_TRY_ASSIGN(
      pass_, gfx_2d::Renderer2DPass::Create(device, assets, {.target_format = target_format}));

  score_ = world_.Create();
  world_.Add<ecs::TextComponent>(score_, {.position = {24, 20}, .style_class = "score"});
  style_.ApplyToWorld(world_);
  return {};
}

void GameUi::Destroy() {
  pass_ = {};
  uploader_ = {};
  font_ = {};
}

void GameUi::SetScore(std::string text) {
  world_.Get<ecs::TextComponent>(score_).text = std::move(text);
}

void GameUi::OpenMenu() {
  constexpr glm::vec2 kCenter{0.5f, 0.5f};
  constexpr f32 kRowHeight = 46.0f;
  constexpr f32 kFirstRow = -190.0f;
  menu_open_ = true;

  panel_ = world_.Create();
  world_.Add<ecs::PanelComponent>(
      panel_, {.anchor = kCenter, .pivot = kCenter, .layer = 1, .style_class = "menu"});
  title_ = world_.Create();
  world_.Add<ecs::TextComponent>(title_, {.position = {0, kFirstRow - 52.0f},
                                          .anchor = kCenter,
                                          .pivot = kCenter,
                                          .layer = 2,
                                          .style_class = "title"});
  for (std::size_t i = 0u; i < items_.size(); ++i) {
    items_[i] = world_.Create();
    world_.Add<ecs::ButtonComponent>(items_[i],
                                     {.position = {0, kFirstRow + kRowHeight * static_cast<f32>(i)},
                                      .anchor = kCenter,
                                      .pivot = kCenter,
                                      .layer = 2,
                                      .style_class = "item"});
    world_.Add<ecs::UIFocusableComponent>(items_[i], {.focused = i == 0u});
  }
  style_.ApplyToWorld(world_);
}

void GameUi::CloseMenu() {
  if (!menu_open_) {
    return;
  }
  menu_open_ = false;
  world_.Destroy(panel_);
  world_.Destroy(title_);
  for (const ecs::Entity item : items_) {
    world_.Destroy(item);
  }
}

void GameUi::SetMenuTitle(std::string text) {
  world_.Get<ecs::TextComponent>(title_).text = std::move(text);
}

void GameUi::SetMenuText(MenuItem item, std::string text) {
  world_.Get<ecs::ButtonComponent>(items_[static_cast<std::size_t>(item)]).text = std::move(text);
}

std::optional<MenuItem> GameUi::StepMenu(const RuntimeFrameState &frame, ui::UINavigation navigate,
                                         bool listening) {
  const auto keys = input::DrainRawKeyEvents();
  if (!menu_open_ || listening) {
    return std::nullopt;
  }
  i32 mouse_x = 0;
  i32 mouse_y = 0;
  input::GetMousePosition(&mouse_x, &mouse_y);
  const ui::UIFrameResult result =
      ui::StepUI(world_, {.viewport_px = {frame.window_width, frame.window_height},
                          .mouse_px = {mouse_x, mouse_y},
                          .mouse_down = input::IsButtonDown(input::Buttons::Left),
                          .shift_held = input::IsKeyDown(input::Keys::Shift),
                          .key_events = keys,
                          .navigate = navigate});
  for (std::size_t i = 0u; result.clicked_count > 0u && i < items_.size(); ++i) {
    if (items_[i] == result.last_clicked) {
      return static_cast<MenuItem>(i);
    }
  }
  return std::nullopt;
}

void GameUi::AddToGraph(rhi::RhiDevice &device, gfx::FrameBuilder &frame) {
  uploader_.Reclaim(device);
  (void)pass_.AddToGraph(frame, {.target = frame.ImportSwapchain(),
                                 .world = &world_,
                                 .pass_name = "GameUi",
                                 .clear_target = false,
                                 .scene = {.unicode_font = &font_},
                                 .font_uploader = &uploader_});
  uploader_.Track(frame);
}
