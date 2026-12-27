#include "modules/editor_outliner/outliner_panel.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <iterator>
#include <string_view>

#include <IconsLucide.h>
#include <imgui.h>

#include <mosaic/app/app.hpp>
#include <mosaic/base/logging.hpp>
#include <mosaic/ecs/ecs.hpp>

#include "host/ui_frame.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/notifications.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/selection.hpp"
#include "modules/editor_core/undo_stack.hpp"
#include "modules/editor_theme/search_field.hpp"
#include "modules/editor_theme/theme_service.hpp"
#include "modules/editor_theme/ui_motion.hpp"

namespace mosaic::editor {

namespace {

MOSAIC_LOG_CATEGORY(LogOutliner, "Outliner", ::mosaic::logging::Priority::Info);

constexpr const char *kPayload = "editor.entities";
// Lengths at a UI scale of 1.
constexpr f32 kRowHeight = 26.0f;
constexpr f32 kIndent = 14.0f;
constexpr f32 kArrowWidth = 16.0f;
constexpr f32 kIconWidth = 22.0f;

[[nodiscard]] f32 Px(f32 at_scale_one) {
  return std::round(at_scale_one * ImGui::GetStyle().FontScaleMain);
}

// By the component that says most about what the entity is.
[[nodiscard]] const char *IconFor(const serialize::TypeRegistry &registry, ecs::World &world,
                                  ecs::Entity entity) {
  struct Mark {
    std::string_view component;
    const char *icon;
  };
  constexpr Mark kMarks[] = {{"camera", ICON_LC_CAMERA},    {"light", ICON_LC_LIGHTBULB},
                             {"rigidbody", ICON_LC_WEIGHT}, {"collider", ICON_LC_SHAPES},
                             {"folder", ICON_LC_FOLDER},    {"transform", ICON_LC_BOX}};
  for (const Mark &mark : kMarks) {
    const serialize::ComponentTypeDesc *type = registry.Find(mark.component);
    if (type != nullptr && type->has != nullptr && type->has(world, entity))
      return mark.icon;
  }
  return ICON_LC_CIRCLE_DASHED;
}

void Glyph(ImDrawList &draw_list, ImVec2 min, f32 width, f32 height, ImU32 color,
           const char *glyph) {
  const ImVec2 size = ImGui::CalcTextSize(glyph);
  draw_list.AddText(ImVec2(std::floor(min.x + (width - size.x) * 0.5f),
                           std::floor(min.y + (height - ImGui::GetFontSize()) * 0.5f)),
                    color, glyph);
}

} // namespace

OutlinerPanel::Stamp OutlinerPanel::Now() const {
  const ecs::World &world = ctx_.document.World();
  return {.generation = ctx_.document.WorldRevision(),
          .hierarchy = ctx_.document.World().Hierarchy().Version(),
          .entities = world.EntityCount(),
          .history = searched_.empty() ? 0u : undo_.Revision(),
          .open_state = open_revision_};
}

void OutlinerPanel::Rebuild() {
  searched_ = search_.data();
  stamp_ = Now();
  rows_.Build(ctx_.document.World(), ctx_.document.Roots(), ctx_.directory, closed_, searched_);
}

void OutlinerPanel::RebuildWhenStale() {
  if (!stamp_ || *stamp_ != Now() || searched_ != search_.data())
    Rebuild();
}

// Opens everything above the entity and scrolls its line into view.
void OutlinerPanel::Reveal(EditId id) {
  const ecs::World &world = ctx_.document.World();
  ecs::Entity entity = ctx_.directory.Resolve(id);
  while (world.IsValid(entity)) {
    const auto *links = world.TryGetConst<ecs::HierarchyComponent>(entity);
    entity = links != nullptr ? links->parent : ecs::InvalidEntity;
    if (world.IsValid(entity) && closed_.erase(ctx_.directory.IdOf(entity)) > 0u)
      ++open_revision_;
  }
  RebuildWhenStale();
  scroll_to_ = rows_.IndexOf(id);
}

void OutlinerPanel::Select(std::span<const EditId> ids) {
  ctx_.selection.Set(ids);
  seen_selection_ = ctx_.selection.Revision();
}

void OutlinerPanel::Run(const char *command) { Report(commands_.Run(*app_, command)); }

void OutlinerPanel::Report(const VoidResult &result) {
  if (result)
    return;
  LOG_WARN(LogOutliner, "{}", result.error().message);
  if (auto *notices = app_->Query<Notifications>())
    notices->Post("outliner", NoticeLevel::Error, "The scene was not changed",
                  result.error().message);
}

void OutlinerPanel::Execute(std::unique_ptr<EditCommand> command) {
  Report(undo_.Execute(std::move(command)));
  undo_.Seal();
}

VoidResult OutlinerPanel::Create(EditId parent) {
  MOSAIC_TRY(undo_.Execute(MakeCreateEntity(ctx_, {.name = "Entity", .parent = parent})));
  undo_.Seal();
  RequestRename();
  return {};
}

void OutlinerPanel::Click(const OutlinerRow &row) {
  const ImGuiIO &io = ImGui::GetIO();
  if (io.KeyShift) {
    const std::vector<EditId> range = RangeSelection(rows_, anchor_, row.id);
    Select(range);
    return;
  }
  anchor_ = row.id;
  if (io.KeyCtrl) {
    ctx_.selection.Toggle(row.id);
    seen_selection_ = ctx_.selection.Revision();
  } else if (!ctx_.selection.Contains(row.id)) {
    Select({&row.id, 1u});
  } else if (ctx_.selection.Ids().size() > 1u) {
    // Narrowing the selection waits for the release, so that all of it can be dragged.
    pressed_in_group_ = row.id;
  }
}

void OutlinerPanel::DragSource(const OutlinerRow &row) {
  if (!ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoHoldToOpenOthers))
    return;
  if (ImGui::GetDragDropPayload() == nullptr) {
    pressed_alone_ = EditId::None;
    pressed_in_group_ = EditId::None;
    if (!ctx_.selection.Contains(row.id))
      Select({&row.id, 1u});
    // In the order they are listed, then those below a closed line.
    std::unordered_set<EditId> left(ctx_.selection.Ids().begin(), ctx_.selection.Ids().end());
    std::vector<EditId> listed;
    for (const OutlinerRow &line : rows_.All()) {
      if (left.erase(line.id) > 0u)
        listed.push_back(line.id);
    }
    std::ranges::copy_if(ctx_.selection.Ids(), std::back_inserter(listed),
                         [&](EditId id) { return left.contains(id); });
    dragged_ = TopLevelOf(ctx_.document.World(), ctx_.directory, listed);
  }
  ImGui::SetDragDropPayload(kPayload, nullptr, 0u);
  const std::string_view name = EntityName(ctx_.document.World(), ctx_.directory.Resolve(row.id));
  if (dragged_.size() == 1u && !name.empty())
    ImGui::TextUnformatted(name.data(), name.data() + name.size());
  else
    ImGui::Text("%zu %s", dragged_.size(), dragged_.size() == 1u ? "entity" : "entities");
  ImGui::EndDragDropSource();
}

// Of the item drawn last. Nothing is accepted, and so nothing highlighted, for a refused drop.
void OutlinerPanel::DropTarget(EditId target) {
  if (!ImGui::BeginDragDropTarget())
    return;
  if (const ImGuiPayload *peeked = ImGui::GetDragDropPayload();
      peeked != nullptr && peeked->IsDataType(kPayload)) {
    if (!CanDrop(ctx_.document.World(), ctx_.directory, dragged_, target)) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_NotAllowed);
    } else if (const ImGuiPayload *payload = ImGui::AcceptDragDropPayload(
                   kPayload, ImGuiDragDropFlags_AcceptBeforeDelivery |
                                 ImGuiDragDropFlags_AcceptNoDrawDefaultRect)) {
      if (target != EditId::None) {
        ImGui::GetWindowDrawList()->AddRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                                            ImGui::GetColorU32(ImGuiCol_DragDropTarget),
                                            ImGui::GetStyle().FrameRounding);
      }
      if (payload->IsDelivery()) {
        Execute(MakeDrop(ctx_, dragged_, target));
        if (closed_.erase(target) > 0u)
          ++open_revision_;
      }
    }
  }
  ImGui::EndDragDropTarget();
}

void OutlinerPanel::DrawContextMenu() {
  if (ImGui::MenuItem(ICON_LC_PENCIL "  Rename", "F2"))
    RequestRename();
  if (ImGui::MenuItem(ICON_LC_PLUS "  Create child"))
    Run("entity.create_child");
  if (ImGui::MenuItem(ICON_LC_COPY "  Duplicate"))
    Run("edit.duplicate");
  if (ImGui::MenuItem(ICON_LC_TRASH_2 "  Delete"))
    Run("edit.delete");
}

void OutlinerPanel::DrawRename(const OutlinerRow &row, f32 left, f32 width) {
  const ImVec2 cursor = ImGui::GetCursorScreenPos();
  const f32 padding = std::max((Px(kRowHeight) - ImGui::GetFontSize()) * 0.5f - Px(1.0f), 0.0f);
  ImGui::SetCursorScreenPos(ImVec2(left - Px(3.0f), ImGui::GetItemRectMin().y + Px(1.0f)));
  ImGui::SetNextItemWidth(width + Px(1.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(Px(3.0f), padding));
  if (focus_rename_) {
    ImGui::SetKeyboardFocusHere();
    focus_rename_ = false;
  }
  ImGui::InputText("##rename", name_.data(), name_.size(), ImGuiInputTextFlags_AutoSelectAll);
  ImGui::PopStyleVar();
  // Escape restores the text and ends the edit; anything else that ends it keeps the new name.
  if (ImGui::IsItemDeactivated()) {
    const std::string_view before =
        EntityName(ctx_.document.World(), ctx_.directory.Resolve(row.id));
    if (!ImGui::IsKeyPressed(ImGuiKey_Escape) && name_[0] != '\0' && before != name_.data())
      Execute(MakeRenameEntity(ctx_, row.id, name_.data()));
    renaming_ = EditId::None;
  }
  ImGui::SetCursorScreenPos(cursor);
}

void OutlinerPanel::DrawRow(const OutlinerRow &row) {
  ecs::World &world = ctx_.document.World();
  if (!world.IsValid(row.entity)) // deleted by a line above; the list is rebuilt next frame
    return;
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  const f32 height = Px(kRowHeight);
  const ImVec2 min = ImGui::GetCursorScreenPos();
  const f32 width = std::max(ImGui::GetContentRegionAvail().x, 1.0f);
  const f32 arrow_left = min.x + static_cast<f32>(row.depth) * Px(kIndent);
  const bool renaming = renaming_ == row.id;

  ImGui::PushID(static_cast<int>(row.entity.index));
  ImGui::SetNextItemAllowOverlap();
  ImGui::InvisibleButton("##row", ImVec2(width, height));
  const ImGuiID row_id = ImGui::GetItemID();
  const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
  const bool over_arrow = row.has_children && hovered && ImGui::GetIO().MousePos.x >= arrow_left &&
                          ImGui::GetIO().MousePos.x < arrow_left + Px(kArrowWidth);
  if (ImGui::IsItemActivated() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    if (over_arrow && searched_.empty()) {
      if (!closed_.erase(row.id))
        closed_.insert(row.id);
      ++open_revision_;
    } else {
      Click(row);
    }
  }
  // A drag has cleared this by now.
  if (ImGui::IsItemHovered() && !over_arrow && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
    Select({&row.id, 1u});
    RequestRename();
  }
  if (ImGui::IsItemDeactivated() && ImGui::IsItemHovered() && pressed_in_group_ == row.id) {
    Select({&row.id, 1u});
  }
  if (ImGui::IsItemDeactivated()) {
    pressed_alone_ = EditId::None;
    pressed_in_group_ = EditId::None;
  }
  if (!renaming && !over_arrow)
    DragSource(row);
  DropTarget(row.id);
  if (ImGui::IsItemClicked(ImGuiMouseButton_Right) && !ctx_.selection.Contains(row.id))
    Select({&row.id, 1u});
  if (ImGui::BeginPopupContextItem("##menu")) {
    DrawContextMenu();
    ImGui::EndPopup();
  }

  const bool selected = ctx_.selection.Contains(row.id);
  const f32 hover_t = AnimFloat(row_id ^ 0x9e3779b9u, hovered ? 1.0f : 0.0f, kHoverSpeed);
  const f32 sel_t = AnimFloat(row_id ^ 0xc2b2ae35u, selected ? 1.0f : 0.0f, kSelectSpeed);
  const ImVec2 row_max(min.x + width, min.y + height);
  if (hover_t > 0.01f && sel_t < 0.99f) {
    draw_list.AddRectFilled(
        min, row_max,
        MultiplyAlpha(ImGui::GetColorU32(ImGuiCol_HeaderHovered), hover_t * (1.0f - sel_t)),
        ImGui::GetStyle().FrameRounding);
  }
  if (sel_t > 0.01f) {
    draw_list.AddRectFilled(min, row_max,
                            MultiplyAlpha(ImGui::GetColorU32(ImGuiCol_HeaderActive), sel_t),
                            ImGui::GetStyle().FrameRounding);
  }
  if (const auto *theme_svc = app_->Query<ThemeService>()) {
    const ThemeTokens &theme = theme_svc->Current();
    if (sel_t > 0.01f) {
      DrawSelectionAccentBar(draw_list, min, row_max, theme, sel_t,
                             ImGui::GetStyle().FontScaleMain);
    }
    if (row.depth > 0u) {
      DrawTreeIndentGuides(draw_list, min.x, Px(kIndent), row.depth, min.y, row_max.y, theme);
    }
  }
  const ImU32 muted = ImGui::GetColorU32(ImGuiCol_TextDisabled);
  if (row.has_children) {
    Glyph(draw_list, ImVec2(arrow_left, min.y), Px(kArrowWidth), height, muted,
          row.open ? ICON_LC_CHEVRON_DOWN : ICON_LC_CHEVRON_RIGHT);
  }
  const f32 icon_left = arrow_left + Px(kArrowWidth);
  Glyph(draw_list, ImVec2(icon_left, min.y), Px(kIconWidth), height, muted,
        IconFor(ctx_.registry, world, row.entity));
  const f32 text_left = icon_left + Px(kIconWidth) + Px(2.0f);
  if (renaming) {
    DrawRename(row, text_left, std::max(min.x + width - text_left, Px(40.0f)));
  } else {
    const std::string_view name = EntityName(world, row.entity);
    char unnamed[32];
    std::string_view label = name;
    ImU32 color = ImGui::GetColorU32(ImGuiCol_Text);
    if (name.empty()) {
      const auto end = std::format_to_n(unnamed, sizeof(unnamed), "Entity {}", row.entity.index);
      label = {unnamed, end.out};
      color = muted;
    }
    draw_list.PushClipRect(ImVec2(text_left, min.y), ImVec2(min.x + width, min.y + height), true);
    draw_list.AddText(ImVec2(text_left, std::floor(min.y + (height - ImGui::GetFontSize()) * 0.5f)),
                      color, label.data(), label.data() + label.size());
    draw_list.PopClipRect();
  }
  ImGui::PopID();
}

void OutlinerPanel::Draw(UiFrame &ui) {
  app_ = &ui.GetApp();
  ImGui::SetNextItemWidth(-1.0f);
  SearchField("##search", "Search", search_, ImGuiInputTextFlags_EscapeClearsAll);
  RebuildWhenStale();

  if (seen_selection_ != ctx_.selection.Revision()) {
    seen_selection_ = ctx_.selection.Revision();
    anchor_ = ctx_.selection.Primary();
    if (anchor_ != EditId::None)
      Reveal(anchor_);
  }
  if (std::exchange(rename_requested_, false)) {
    const EditId primary = ctx_.selection.Primary();
    const ecs::Entity entity = ctx_.directory.Resolve(primary);
    if (ctx_.document.World().IsValid(entity)) {
      search_[0] = '\0';
      RebuildWhenStale();
      Reveal(primary);
      renaming_ = primary;
      focus_rename_ = true;
      const std::string_view name = EntityName(ctx_.document.World(), entity);
      name_ = {};
      std::memcpy(name_.data(), name.data(), std::min(name.size(), name_.size() - 1u));
    }
  }

  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
  const bool visible = ImGui::BeginChild("##hierarchy");
  ImGui::PopStyleVar();
  if (visible) {
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, Px(1.0f)));
    const f32 height = Px(kRowHeight);
    const f32 pitch = height + Px(1.0f);
    if (scroll_to_) {
      const f32 top = static_cast<f32>(*scroll_to_) * pitch;
      const f32 view = ImGui::GetWindowHeight();
      if (top < ImGui::GetScrollY())
        ImGui::SetScrollY(top);
      else if (top + pitch > ImGui::GetScrollY() + view)
        ImGui::SetScrollY(top + pitch - view);
      scroll_to_.reset();
    }
    if (rows_.All().empty()) {
      const ImVec2 avail = ImGui::GetContentRegionAvail();
      const char *msg = search_[0] != '\0' ? "No matching entities" : "Scene is empty";
      const ImVec2 text_sz = ImGui::CalcTextSize(msg);
      ImGui::Dummy(ImVec2(0.0f, std::max(Px(16.0f), avail.y * 0.25f)));
      ImGui::SetCursorPosX(std::max(0.0f, (avail.x - text_sz.x) * 0.5f));
      ImGui::TextDisabled("%s", msg);
      if (search_[0] == '\0') {
        ImGui::Dummy(ImVec2(0.0f, Px(6.0f)));
        const f32 btn_w = std::min(Px(140.0f), std::max(avail.x - Px(16.0f), Px(80.0f)));
        ImGui::SetCursorPosX(std::max(0.0f, (avail.x - btn_w) * 0.5f));
        if (ImGui::Button(ICON_LC_PLUS "  Create entity", ImVec2(btn_w, Px(28.0f)))) {
          Run("entity.create");
        }
      }
    } else {
      ImGuiListClipper clipper;
      clipper.Begin(static_cast<int>(rows_.All().size()), pitch);
      if (renaming_ != EditId::None) {
        if (const std::optional<u32> line = rows_.IndexOf(renaming_))
          clipper.IncludeItemByIndex(static_cast<int>(*line));
        else
          renaming_ = EditId::None;
      }
      while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
          DrawRow(rows_.All()[static_cast<size_t>(i)]);
      }
    }
    // The area below the lines takes drops to the top level; it is never less than one line.
    ImGui::InvisibleButton("##below", ImVec2(std::max(ImGui::GetContentRegionAvail().x, 1.0f),
                                             std::max(ImGui::GetContentRegionAvail().y, height)));
    if (ImGui::IsItemClicked())
      Select({});
    DropTarget(EditId::None);
    if (ImGui::BeginPopupContextItem("##below_menu")) {
      if (ImGui::MenuItem(ICON_LC_PLUS "  Create entity"))
        Run("entity.create");
      ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
  }
  ImGui::EndChild();
}

} // namespace mosaic::editor
