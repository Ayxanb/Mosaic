#include "modules/editor_shell/command_palette.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <memory>

#include <IconsLucide.h>
#include <imgui.h>
#include <imgui_internal.h>

#include <mosaic/app/app.hpp>
#include <mosaic/base/type_id.hpp>
#include <mosaic/core/cvar.hpp>
#include <mosaic/ecs/components_core.hpp>

#include "modules/editor_core/asset_drag.hpp"
#include "modules/editor_core/asset_hooks.hpp"
#include "modules/editor_core/asset_list.hpp"
#include "modules/editor_core/asset_preview.hpp"
#include "modules/editor_core/code_editor.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/file_actions.hpp"
#include "modules/editor_core/fuzzy_match.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/selection.hpp"
#include "modules/editor_core/notifications.hpp"
#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/search_field.hpp"
#include "modules/editor_theme/ui_motion.hpp"

namespace mosaic::editor {

namespace {

constexpr const char *kPopup = "##shell_palette";
// Lengths at a UI scale of 1.
constexpr f32 kWidth = 620.0f;
constexpr f32 kPadding = 10.0f;
constexpr f32 kSearchPadding = 9.0f;
constexpr f32 kRowHeight = 32.0f;
constexpr f32 kRows = 10.0f;
constexpr f32 kIconColumn = 34.0f;
constexpr f32 kColumnGap = 14.0f;

[[nodiscard]] f32 TextWidth(std::string_view text) {
  return ImGui::CalcTextSize(text.data(), text.data() + text.size()).x;
}

} // namespace

void CommandPalette::Collect(const ShellContext &context, const PaletteSources &sources) {
  entries_.clear();
  for (const CommandDesc &command : context.commands.All()) {
    // Workspaces are listed as what they are, and the palette is already open.
    const bool workspace = std::ranges::any_of(
        sources.workspaces, [&](const Workspace &w) { return command.id == "workspace." + w.id; });
    if (!workspace && command.id != "palette.open")
      entries_.push_back({Kind::Command, command.title, command.id});
  }
  for (const Workspace &workspace : sources.workspaces)
    entries_.push_back({Kind::Workspace, workspace.name, "workspace." + workspace.id});

  for (const std::string &directory : context.app.Query<FileActions>()->RecentProjects()) {
    if (directory != sources.project.Root())
      entries_.push_back({Kind::Project, directory, directory});
  }

  const ecs::World &world = sources.scene.World();
  for (const ecs::Entity entity : world.Entities()) {
    const auto *name = world.TryGetConst<ecs::NameComponent>(entity);
    if (name != nullptr && !name->Get().empty())
      entries_.push_back(
          {Kind::Entity, std::string(name->Get()), {}, sources.directory.IdOf(entity)});
  }

  if (sources.project.IsOpen()) {
    const auto add = [&](const std::vector<std::string> &paths) {
      for (const std::string &path : paths)
        entries_.push_back({Kind::Asset, path, path});
    };
    if (const AssetList *kept = context.app.Query<AssetList>(); kept && kept->paths) {
      add(*kept->paths);
    } else if (const auto paths = sources.project.Files()) {
      add(*paths);
    } else {
      context.notices.Post("palette.assets", NoticeLevel::Error, "Assets cannot be listed",
                           paths.error().message);
    }
  }

  if (sources.cvars != nullptr) {
    const size_t first = entries_.size();
    sources.cvars->ForEach([this](cvar::ICVar &variable) {
      if (!HasFlag(variable.Flags(), cvar::CVarFlags::Hidden))
        entries_.push_back({Kind::CVar, std::string(variable.Name())});
    });
    std::ranges::sort(entries_.begin() + static_cast<std::ptrdiff_t>(first), entries_.end(), {},
                      &Entry::label);
  }

  labels_.clear();
  labels_.reserve(entries_.size());
  for (const Entry &entry : entries_)
    labels_.push_back(entry.label);
}

void CommandPalette::Search() {
  RankByQuery(query_.data(), labels_, results_);
  selected_ = 0u;
  highlight_valid_ = false;
  scroll_to_selected_ = true;
}

bool CommandPalette::Actionable(const ShellContext &context, const PaletteSources &sources,
                                const Entry &entry) {
  switch (entry.kind) {
  case Kind::Command:
  case Kind::Workspace:
    return context.commands.IsEnabled(context.app, entry.id);
  case Kind::Project:
  case Kind::Entity:
  case Kind::Asset:
    return true;
  case Kind::CVar: {
    // Only a switch has a next value; the others are shown with theirs.
    const std::shared_ptr<cvar::ICVar> variable = sources.cvars->Find(entry.label);
    return variable != nullptr && variable->TypeHash() == static_cast<u64>(TypeIdOf<bool>());
  }
  }
  return false;
}

void CommandPalette::Pick(const ShellContext &context, const PaletteSources &sources,
                          const Entry &entry) {
  switch (entry.kind) {
  case Kind::Command:
  case Kind::Workspace:
    RunCommand(context, entry.id);
    break;
  case Kind::Entity:
    sources.selection.Set(entry.entity);
    break;
  case Kind::Project:
    context.app.Query<FileActions>()->OpenProject(entry.id);
    break;
  case Kind::Asset: {
    const AssetKind kind = KindOfPath(entry.id);
    const auto *hooks = context.app.Query<AssetHooks>();
    if (kind == AssetKind::Scene) {
      context.app.Query<FileActions>()->OpenSceneAsset(entry.id);
    } else if (kind == AssetKind::Material && hooks && hooks->open_material) {
      hooks->open_material(entry.id);
    } else if (kind == AssetKind::AnimGraph && hooks && hooks->open_anim_graph) {
      hooks->open_anim_graph(entry.id);
    } else if (kind == AssetKind::Code) {
      if (auto *editor = context.app.Query<CodeEditorService>(); editor && editor->IsConfigured()) {
        if (const VoidResult opened = editor->OpenVirtualFile(sources.project, entry.id); !opened) {
          context.notices.Post("palette.code", NoticeLevel::Error, "Cannot open in code editor",
                               opened.error().message);
        }
      } else {
        context.app.Query<AssetPreview>()->Show(entry.id);
      }
    } else {
      context.app.Query<AssetPreview>()->Show(entry.id);
    }
    break;
  }
  case Kind::CVar:
    if (const std::shared_ptr<cvar::ICVar> variable = sources.cvars->Find(entry.label)) {
      const bool on = variable->ToString() == "true";
      if (const VoidResult set = variable->FromString(on ? "false" : "true"); !set)
        context.notices.Post("palette.cvar", NoticeLevel::Error, "The variable cannot be changed",
                             set.error().message);
    }
    break;
  }
}

void CommandPalette::DrawResults(const ShellContext &context, const PaletteSources &sources,
                                 const Entry *&picked) {
  const ThemeTokens &theme = context.theme;
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  if (results_.empty()) {
    const ImVec2 min = ImGui::GetCursorScreenPos();
    const ImVec2 size = ImGui::GetContentRegionAvail();
    CenteredText(draw_list, min, ImVec2(min.x + size.x, min.y + size.y),
                 Color(theme.colors.text_muted), "No results");
    return;
  }

  const f32 row = context.Px(kRowHeight);
  const bool mouse_moved =
      ImGui::GetIO().MouseDelta.x != 0.0f || ImGui::GetIO().MouseDelta.y != 0.0f;
  if (scroll_to_selected_) {
    const f32 top = static_cast<f32>(selected_) * row;
    const f32 scroll = ImGui::GetScrollY();
    const f32 height = ImGui::GetWindowHeight();
    if (top < scroll)
      ImGui::SetScrollY(top);
    else if (top + row > scroll + height)
      ImGui::SetScrollY(top + row - height);
    scroll_to_selected_ = false;
  }

  const ImVec2 list_origin = ImGui::GetCursorScreenPos();
  const f32 list_width = ImGui::GetContentRegionAvail().x;
  const f32 target_y = static_cast<f32>(selected_) * row;
  if (!highlight_valid_) {
    highlight_y_ = target_y;
    highlight_valid_ = true;
  } else {
    highlight_y_ = Damp(highlight_y_, target_y, kSelectSpeed * 1.5f, MotionDelta());
  }
  const ImVec2 hl_min(list_origin.x, list_origin.y + highlight_y_);
  const ImVec2 hl_max(list_origin.x + list_width, hl_min.y + row);
  draw_list.AddRectFilled(hl_min, hl_max, ImGui::GetColorU32(ImGuiCol_HeaderActive),
                          ImGui::GetStyle().FrameRounding);
  DrawSelectionAccentBar(draw_list, hl_min, hl_max, theme, 1.0f, context.scale);

  ImGuiListClipper clipper;
  clipper.Begin(static_cast<int>(results_.size()), row);
  while (clipper.Step()) {
    for (int n = clipper.DisplayStart; n < clipper.DisplayEnd; ++n) {
      const Entry &entry = entries_[results_[static_cast<size_t>(n)]];
      const CommandDesc *command = entry.kind == Kind::Command || entry.kind == Kind::Workspace
                                       ? context.commands.Find(entry.id)
                                       : nullptr;
      std::string icon;
      std::string detail;
      switch (entry.kind) {
      case Kind::Command:
        icon =
            command != nullptr && !command->icon.empty() ? command->icon : ICON_LC_SQUARE_TERMINAL;
        detail = command != nullptr ? command->category : std::string();
        break;
      case Kind::Workspace: {
        const auto found = std::ranges::find_if(sources.workspaces, [&](const Workspace &w) {
          return entry.id == "workspace." + w.id;
        });
        icon = found != sources.workspaces.end() ? found->icon : std::string();
        detail = "Workspace";
        break;
      }
      case Kind::Project:
        icon = ICON_LC_FOLDER_OPEN;
        detail = "Recent project";
        break;
      case Kind::Entity:
        icon = ICON_LC_BOX;
        detail = "Entity";
        break;
      case Kind::Asset:
        icon = ICON_LC_FILE;
        detail = "Asset";
        break;
      case Kind::CVar:
        icon = ICON_LC_SLIDERS_HORIZONTAL;
        if (const auto variable = sources.cvars->Find(entry.label))
          detail = variable->ToString();
        break;
      }
      const std::string shortcut = ShortcutText(command);
      const std::string missing =
          command != nullptr ? context.commands.WhyDisabled(context.app, entry.id) : std::string();
      const bool enabled = missing.empty();
      if (!enabled)
        detail = missing;

      ImGui::PushID(n);
      ImGui::BeginDisabled(!enabled);
      if (ImGui::InvisibleButton("##row", ImVec2(list_width, row)))
        picked = &entry;
      const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
      if (hovered && mouse_moved)
        selected_ = static_cast<u32>(n);
      const ImVec2 min = ImGui::GetItemRectMin();
      const ImVec2 max = ImGui::GetItemRectMax();
      const bool is_selected = selected_ == static_cast<u32>(n);

      const f32 text_y = std::floor((min.y + max.y - ImGui::GetFontSize()) * 0.5f);
      const f32 icon_column = context.Px(kIconColumn);
      CenteredText(draw_list, min, ImVec2(min.x + icon_column, max.y),
                   Color(is_selected ? theme.colors.accent : theme.colors.text_muted), icon);

      f32 right = max.x - context.Px(kPadding);
      if (!shortcut.empty()) {
        const f32 badge_w = DrawKeycapBadge(draw_list, ImVec2(right, (min.y + max.y) * 0.5f),
                                            shortcut, theme, context.scale);
        right -= badge_w + context.Px(kColumnGap);
      }
      if (!detail.empty()) {
        right -= TextWidth(detail);
        draw_list.AddText(ImVec2(right, text_y), Color(theme.colors.text_muted), detail.data(),
                          detail.data() + detail.size());
        right -= context.Px(kColumnGap);
      }

      draw_list.PushClipRect(ImVec2(min.x + icon_column, min.y), ImVec2(right, max.y), true);
      draw_list.AddText(ImVec2(min.x + icon_column, text_y), Color(theme.colors.text_primary),
                        entry.label.c_str());
      draw_list.PopClipRect();
      ImGui::EndDisabled();
      ImGui::PopID();
    }
  }
}

const CommandPalette::Entry *CommandPalette::DrawContents(const ShellContext &context,
                                                          const PaletteSources &sources,
                                                          f32 presence, bool active) {
  const f32 padding = context.Px(kPadding);
  const f32 spacing = ImGui::GetStyle().ItemSpacing.y;
  const ImVec2 min = ImGui::GetWindowPos();
  const ImVec2 size = ImGui::GetWindowSize();
  const ImVec2 max(min.x + size.x, min.y + size.y);
  ImDrawList &win_dl = *ImGui::GetWindowDrawList();
  DrawGlassSurface(win_dl, min, max, ImGui::GetStyle().WindowRounding, context.theme, presence);

  // The field keeps the keyboard: Enter or a click in the list would otherwise take it away.
  if (active &&
      (ImGui::IsWindowAppearing() || (!ImGui::IsAnyItemActive() && !ImGui::IsAnyMouseDown())))
    ImGui::SetKeyboardFocusHere();
  ImGui::SetNextItemWidth(-1.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                      ImVec2(context.Px(kPadding), context.Px(kSearchPadding)));
  const bool edited =
      SearchField("##query", "Search commands, entities, assets and settings", query_);
  ImGui::PopStyleVar();
  if (edited && active)
    Search();
  const f32 sep_y = std::floor(ImGui::GetCursorScreenPos().y - spacing * 0.5f) + 0.5f;
  win_dl.AddLine(ImVec2(min.x + padding, sep_y), ImVec2(max.x - padding, sep_y),
                 ImGui::ColorConvertFloat4ToU32(VeilColor(
                     context.theme, context.theme.polarity == ThemePolarity::Dark ? 0.08f : 0.10f)),
                 1.0f);

  const u32 count = static_cast<u32>(results_.size());
  if (active && count > 0u) {
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) {
      selected_ = (selected_ + 1u) % count;
      scroll_to_selected_ = true;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) {
      selected_ = (selected_ + count - 1u) % count;
      scroll_to_selected_ = true;
    }
  }

  const Entry *picked = nullptr;
  if (active && count > 0u &&
      (ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
       ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)))
    picked = &entries_[results_[selected_]];

  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
  if (ImGui::BeginChild("##results", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None,
                        ImGuiWindowFlags_NoNav |
                            (active ? ImGuiWindowFlags_None : ImGuiWindowFlags_NoInputs)))
    DrawResults(context, sources, picked);
  ImGui::EndChild();
  ImGui::PopStyleVar(2);
  return active ? picked : nullptr;
}

void CommandPalette::Draw(const ShellContext &context, const PaletteSources &sources) {
  if (open_requested_) {
    open_requested_ = false;
    close_requested_ = false;
    open_ = true;
    leaving_ = false;
    highlight_valid_ = false;
    query_[0] = '\0';
    Collect(context, sources);
    Search();
    ImGui::OpenPopup(kPopup);
  }
  if (!open_ && !leaving_)
    return;
  const f32 eased = Presence(ImHashStr(kPopup), open_);
  if (eased <= 0.0f) {
    leaving_ = false;
    return;
  }

  const f32 padding = context.Px(kPadding);
  const f32 search_height = ImGui::GetFontSize() + 2.0f * context.Px(kSearchPadding);
  const f32 spacing = ImGui::GetStyle().ItemSpacing.y;
  const ImVec2 display = ImGui::GetMainViewport()->Size;
  const ImVec2 size(
      std::min(context.Px(kWidth), display.x - 2.0f * padding),
      std::min(2.0f * padding + search_height + spacing + kRows * context.Px(kRowHeight),
               display.y - 2.0f * padding));
  const f32 slide_y = std::round((1.0f - eased) * context.Px(14.0f));
  ImGui::SetNextWindowPos(ImVec2(std::floor((display.x - size.x) * 0.5f),
                                 std::floor((display.y - size.y) * 0.45f) + slide_y));
  ImGui::SetNextWindowSize(size);
  ImGui::PushStyleVar(ImGuiStyleVar_Alpha, std::max(0.05f, eased));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padding, padding));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  constexpr ImGuiWindowFlags kFlags =
      ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBackground |
      ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoNav |
      ImGuiWindowFlags_NoScrollWithMouse;
  if (!open_) {
    // No popup any more: what was picked may have opened one, and has the keyboard.
    ImGui::Begin("##palette_leaving", nullptr,
                 kFlags | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::PopStyleVar(2);
    (void)DrawContents(context, sources, eased, false);
    ImGui::End();
    ImGui::PopStyleVar();
    return;
  }
  const bool visible = ImGui::BeginPopupModal(kPopup, nullptr, kFlags);
  ImGui::PopStyleVar(2);
  if (!visible) {
    ImGui::PopStyleVar();
    open_ = false;
    return;
  }

  const Entry *picked = DrawContents(context, sources, eased, true);
  const bool outside = ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
                       !ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows |
                                               ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
  if (picked != nullptr && !Actionable(context, sources, *picked))
    picked = nullptr;
  // Closed before running, so that a command may open a popup of its own.
  if (picked != nullptr || outside || close_requested_ ||
      ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
    close_requested_ = false;
    open_ = false;
    leaving_ = true;
    scroll_to_selected_ = true;
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
  ImGui::PopStyleVar();
  if (picked != nullptr)
    Pick(context, sources, *picked);
}

} // namespace mosaic::editor
