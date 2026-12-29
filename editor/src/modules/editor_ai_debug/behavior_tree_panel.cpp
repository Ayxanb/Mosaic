#include "modules/editor_ai_debug/behavior_tree_panel.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>

#include <IconsLucide.h>
#include <imgui.h>

#include <mosaic/app/app.hpp>

#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/selection.hpp"
#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/theme_service.hpp"
#include "modules/editor_theme/text.hpp"

namespace mosaic::editor {

namespace {

constexpr f32 kKeysWidth = 240.0f;
constexpr f32 kMargin = 12.0f;

[[nodiscard]] const char *IconOf(ai::BtNodeKind kind) noexcept {
  switch (kind) {
  case ai::BtNodeKind::Sequence:
    return ICON_LC_ARROW_RIGHT;
  case ai::BtNodeKind::Selector:
    return ICON_LC_GIT_BRANCH;
  case ai::BtNodeKind::Parallel:
    return ICON_LC_COLUMNS_2;
  case ai::BtNodeKind::Inverter:
    return ICON_LC_ARROW_UP_DOWN;
  case ai::BtNodeKind::Succeeder:
    return ICON_LC_CHECK;
  case ai::BtNodeKind::Repeater:
    return ICON_LC_REPEAT;
  case ai::BtNodeKind::Action:
    return ICON_LC_PLAY;
  case ai::BtNodeKind::Condition:
    return ICON_LC_CIRCLE_QUESTION_MARK;
  case ai::BtNodeKind::UtilitySelector:
    return ICON_LC_GAUGE;
  case ai::BtNodeKind::UtilityOption:
    return ICON_LC_CIRCLE_DOT;
  }
  return ICON_LC_CIRCLE;
}

} // namespace

void BehaviorTreePanel::Draw() {
  scale_ = ImGui::GetStyle().FontScaleMain;
  ecs::World &world = app_.Query<SceneDocument>()->World();
  const ecs::Entity entity =
      app_.Query<EntityDirectory>()->Resolve(app_.Query<SelectionService>()->Primary());
  const auto *component =
      world.IsValid(entity) ? world.TryGetConst<ai::BehaviorTreeComponent>(entity) : nullptr;
  if (component == nullptr || component->tree == nullptr) {
    arranged_.reset();
    EmptyState(app_.Query<ThemeService>()->Current(), ICON_LC_NETWORK, "No behavior tree to watch",
               "Trees are built in code. Play the game and select an entity that has one.");
    return;
  }
  if (arranged_ != component->tree) {
    arranged_ = component->tree;
    picture_ = ArrangeTree(*arranged_);
  }
  const ImVec2 room = ImGui::GetContentRegionAvail();
  const f32 keys = std::min(kKeysWidth * scale_, std::floor(room.x * 0.4f));
  if (ImGui::BeginChild("tree", {room.x - keys - ImGui::GetStyle().ItemSpacing.x, 0.0f},
                        ImGuiChildFlags_None,
                        ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoBackground)) {
    DrawTree(*component);
  }
  ImGui::EndChild();
  ImGui::SameLine();
  if (ImGui::BeginChild("keys", {0.0f, 0.0f}, ImGuiChildFlags_None,
                        ImGuiWindowFlags_NoBackground)) {
    DrawKeys(component->blackboard);
  }
  ImGui::EndChild();
}

void BehaviorTreePanel::DrawTree(const ai::BehaviorTreeComponent &component) {
  const ThemeTokens &theme = app_.Query<ThemeService>()->Current();
  const ThemeTokens::Colors &colors = theme.colors;
  const std::vector<u8> running = RunningNodes(*arranged_, component.blackboard);
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();

  const f32 margin = kMargin * scale_;
  const ImVec2 content(picture_.size.x * scale_ + 2.0f * margin,
                       picture_.size.y * scale_ + 2.0f * margin);
  const ImVec2 room = ImGui::GetContentRegionAvail();
  const ImVec2 start = ImGui::GetCursorScreenPos();
  const ImVec2 origin(std::floor(start.x + margin + std::max((room.x - content.x) * 0.5f, 0.0f)),
                      start.y + margin);
  ImGui::Dummy(content);
  const bool hovered = ImGui::IsWindowHovered();
  if (hovered && ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
    ImGui::SetScrollX(ImGui::GetScrollX() - ImGui::GetIO().MouseDelta.x);
    ImGui::SetScrollY(ImGui::GetScrollY() - ImGui::GetIO().MouseDelta.y);
  }

  const auto color = [](const glm::vec4 &value, f32 alpha) {
    return ToImU32({value.r, value.g, value.b, value.a * alpha});
  };
  const ImVec2 size(TreePicture::kNode.x * scale_, TreePicture::kNode.y * scale_);
  const auto corner = [&](const TreePicture::Item &item) {
    return ImVec2(std::floor(origin.x + item.position.x * scale_),
                  std::floor(origin.y + item.position.y * scale_));
  };
  // The running branch is drawn over the others where they share a line.
  for (const bool live : {false, true}) {
    for (const TreePicture::Item &item : picture_.items) {
      if (item.parent == U32_MAX) {
        continue;
      }
      const TreePicture::Item &parent = picture_.items[item.parent];
      if ((running[item.node] != 0u && running[parent.node] != 0u) != live) {
        continue;
      }
      const ImVec2 from = corner(parent);
      const ImVec2 to = corner(item);
      const f32 middle = std::floor((from.y + size.y + to.y) * 0.5f);
      const ImVec2 points[] = {{from.x + size.x * 0.5f, from.y + size.y},
                               {from.x + size.x * 0.5f, middle},
                               {to.x + size.x * 0.5f, middle},
                               {to.x + size.x * 0.5f, to.y}};
      draw_list.AddPolyline(points, 4,
                            live ? color(colors.success, 1.0f) : color(colors.text_muted, 0.4f),
                            (live ? 2.0f : 1.0f) * scale_);
    }
  }
  const f32 rounding = theme.geometry.control_rounding_px * scale_;
  const f32 line = ImGui::GetTextLineHeight();
  for (const TreePicture::Item &item : picture_.items) {
    const ImVec2 min = corner(item);
    const ImVec2 max(min.x + size.x, min.y + size.y);
    if (!ImGui::IsRectVisible(min, max)) {
      continue;
    }
    const bool live = running[item.node] != 0u;
    const ai::BtNodeKind kind = arranged_->nodes[item.node].kind;
    draw_list.AddRectFilled(min, max, ImGui::GetColorU32(ImGuiCol_PopupBg), rounding);
    draw_list.AddRect(min, max,
                      live ? color(colors.success, 1.0f) : color(colors.text_muted, 0.35f),
                      rounding, (live ? 1.5f : 1.0f) * scale_);
    const f32 y = std::floor(min.y + (size.y - line) * 0.5f);
    draw_list.AddText({min.x + 10.0f * scale_, y},
                      live ? color(colors.success, 1.0f) : color(colors.text_muted, 1.0f),
                      IconOf(kind));
    const std::string &given = arranged_->nodes[item.node].name;
    const std::string_view name = given.empty() ? TreeNodeName(kind) : std::string_view(given);
    const ImVec4 room_for_name(min.x, min.y, max.x - 8.0f * scale_, max.y);
    draw_list.AddText(nullptr, 0.0f, {min.x + 32.0f * scale_, y},
                      live ? color(colors.text_primary, 1.0f) : color(colors.text_muted, 1.0f),
                      name.data(), name.data() + name.size(), 0.0f, &room_for_name);
    if (hovered && ImGui::IsMouseHoveringRect(min, max) && !given.empty()) {
      const std::string_view what = TreeNodeName(kind);
      ImGui::SetTooltip("%s\n%.*s", given.c_str(), static_cast<int>(what.size()), what.data());
    }
    // Tells nodes without a name apart.
    const std::string number = std::to_string(item.node);
    const ImVec2 at(max.x - ImGui::CalcTextSize(number.c_str()).x * kSmallText - 6.0f * scale_,
                    min.y + 3.0f * scale_);
    draw_list.AddText(ImGui::GetFont(), ImGui::GetFontSize() * kSmallText, at,
                      color(colors.text_muted, 0.8f), number.c_str());
  }
}

void BehaviorTreePanel::DrawKeys(const ai::Blackboard &blackboard) {
  ImGui::TextDisabled("Blackboard");
  if (blackboard.Values().empty()) {
    ImGui::TextDisabled("Nothing is stored yet");
    return;
  }
  entries_.clear();
  for (const Entry &entry : blackboard.Values()) {
    entries_.push_back(&entry);
  }
  std::ranges::sort(entries_, {},
                    [](const Entry *entry) { return std::string_view(entry->first); });
  if (ImGui::BeginTable("##values", 2, ImGuiTableFlags_NoSavedSettings)) {
    for (const Entry *entry : entries_) {
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::TextUnformatted(entry->first.c_str());
      ImGui::TableNextColumn();
      ImGui::TextUnformatted(BlackboardText(entry->second).c_str());
    }
    ImGui::EndTable();
  }
}

} // namespace mosaic::editor
