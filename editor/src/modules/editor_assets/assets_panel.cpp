#include "modules/editor_assets/assets_panel.hpp"

#include <algorithm>
#include <array>
#include <utility>

#include <mosaic/app/app.hpp>
#include <mosaic/platform/process.hpp>
#include <mosaic/serialize/type_registry.hpp>

#include "host/ui_frame.hpp"
#include "modules/editor_assets/asset_library.hpp"
#include "modules/editor_assets/asset_ops.hpp"
#include "modules/editor_assets/asset_ui.hpp"
#include "modules/editor_assets/log.hpp"
#include "modules/editor_assets/thumbnails.hpp"
#include "modules/editor_core/asset_hooks.hpp"
#include "modules/editor_core/asset_preview.hpp"
#include "modules/editor_core/code_editor.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/file_actions.hpp"
#include "modules/editor_core/notifications.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_core/unsaved_changes.hpp"
#include "modules/editor_theme/search_field.hpp"
#include "modules/editor_theme/theme_service.hpp"
#include "modules/editor_theme/ui_motion.hpp"
#include "modules/editor_theme/text.hpp"

namespace mosaic::editor {

namespace {

constexpr size_t kMostUsersShown = 8u;

// Lengths at a UI scale of 1.
constexpr f32 kRowHeight = 26.0f;
constexpr f32 kIndent = 14.0f;
constexpr f32 kArrowWidth = 16.0f;
constexpr f32 kIconWidth = 22.0f;
constexpr f32 kCellWidth = 92.0f;
constexpr f32 kCellInset = 6.0f;

void Glyph(ImDrawList &draw_list, ImVec2 min, ImVec2 size, ImU32 color, const char *glyph) {
  const ImVec2 extent = ImGui::CalcTextSize(glyph);
  draw_list.AddText(ImVec2(std::floor(min.x + (size.x - extent.x) * 0.5f),
                           std::floor(min.y + (size.y - ImGui::GetFontSize()) * 0.5f)),
                    color, glyph);
}

// The longest beginning of `text` that fits, with dots when something is missing.
[[nodiscard]] std::string Fit(std::string_view text, f32 width) {
  const auto measure = [](std::string_view part) {
    return ImGui::CalcTextSize(part.data(), part.data() + part.size()).x;
  };
  if (measure(text) <= width) {
    return std::string(text);
  }
  constexpr std::string_view kDots = "...";
  const f32 room = width - measure(kDots);
  size_t end = 0u;
  while (end < text.size()) {
    size_t next = end + 1u;
    while (next < text.size() && (static_cast<u8>(text[next]) & 0xC0u) == 0x80u) {
      ++next;
    }
    if (measure(text.substr(0u, next)) > room) {
      break;
    }
    end = next;
  }
  return std::string(text.substr(0u, end)) + std::string(kDots);
}

// What the create menu offers.
struct NewAsset {
  AssetKind kind = AssetKind::Other;
  const char *menu = nullptr;
  const char *label = nullptr; // of the path in the dialog
  const char *name = nullptr;  // of the file, until the user changes it
  const char *suffix = "";
  VoidResult (*create)(const ProjectManager &, std::string_view path) = nullptr;

  [[nodiscard]] constexpr bool IsFolder() const noexcept { return kind == AssetKind::Other; }
};
constexpr std::array<NewAsset, 6> kNewAssets{{
    {.menu = ICON_LC_FOLDER_PLUS "  New Folder...",
     .label = "Folder path",
     .name = "new_folder",
     .create = &CreateAssetFolder},
    {AssetKind::Scene, ICON_LC_CLAPPERBOARD "  New Scene...", "Scene path (.scene.json)",
     "new_scene.scene.json", ".scene.json", &CreateSceneFile},
    {AssetKind::Material, ICON_LC_PALETTE "  New Material...", "Material path (.mat.json)",
     "new_material.mat.json", ".mat.json", &CreateMaterialFile},
    {AssetKind::AnimGraph, ICON_LC_WORKFLOW "  New Animation Graph...",
     "Animation graph path (.animgraph)", "new_graph.animgraph", ".animgraph",
     &CreateAnimGraphFile},
    {AssetKind::Prefab, ICON_LC_PACKAGE "  New Prefab...", "Prefab path (.prefab.json)",
     "new_prefab.prefab.json", ".prefab.json", &CreatePrefabFile},
    {AssetKind::Shader, ICON_LC_FILE_CODE "  New Shader...", "Shader path (.slang)",
     "new_shader.slang", ".slang", &CreateShaderFile},
}};

[[nodiscard]] const char *MarkIcon(AssetMark mark) noexcept {
  return mark == AssetMark::Patched ? ICON_LC_DIFF : ICON_LC_LAYERS;
}

[[nodiscard]] bool ToolButton(const char *id, const char *icon, const char *tooltip, bool down) {
  const f32 side = ImGui::GetFrameHeight();
  ImGui::PushStyleColor(ImGuiCol_Button, down ? ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive)
                                              : ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, ImGui::GetStyle().FramePadding.y));
  ImGui::PushID(id);
  const bool pressed = ImGui::Button(icon, ImVec2(side, side));
  ImGui::PopID();
  ImGui::PopStyleVar();
  ImGui::PopStyleColor();
  ImGui::SetItemTooltip("%s", tooltip);
  return pressed;
}

// The background of a row or cell; both shares are 0 to 1.
void Highlight(ImDrawList &draw_list, ImVec2 min, ImVec2 max, f32 hovered, f32 selected) {
  const f32 rounding = ImGui::GetStyle().FrameRounding;
  if (hovered > 0.01f && selected < 0.99f) {
    draw_list.AddRectFilled(
        min, max,
        MultiplyAlpha(ImGui::GetColorU32(ImGuiCol_HeaderHovered), hovered * (1.0f - selected)),
        rounding);
  }
  if (selected > 0.01f) {
    draw_list.AddRectFilled(
        min, max, MultiplyAlpha(ImGui::GetColorU32(ImGuiCol_HeaderActive), selected), rounding);
  }
}

void FileTooltip(const AssetSnapshot &snapshot, const AssetFile &file) {
  if (!ImGui::BeginItemTooltip()) {
    return;
  }
  ImGui::TextUnformatted(file.path.c_str());
  const AssetMark mark = MarkOf(file);
  for (size_t i = 0u; i < file.packs.size(); ++i) {
    const std::string &pack = snapshot.index.packs[file.packs[i]].manifest.id;
    const char *verb = i == 0u ? "" : mark == AssetMark::Patched ? "patched by " : "overridden by ";
    ImGui::TextDisabled("%s%s", verb, pack.c_str());
  }
  ImGui::EndTooltip();
}

} // namespace

std::string AssetsPanel::SelectedFile() const {
  return FindFile(library_.Snapshot()->index, selected_) != nullptr ? selected_ : std::string();
}

std::string AssetsPanel::SelectedDirectory() const {
  if (SelectedFile().empty()) {
    return selected_;
  }
  const size_t slash = selected_.rfind('/');
  return slash == std::string::npos ? std::string() : selected_.substr(0u, slash);
}

void AssetsPanel::Reset() {
  directory_.clear();
  selected_.clear();
  open_.clear();
  ++open_revision_;
}

void AssetsPanel::Run(const char *command) {
  const VoidResult ran = app_->Query<CommandRegistry>()->Run(*app_, command);
  if (ran) {
    return;
  }
  MOSAIC_LOG_WARN(LogAssets, "{}", ran.error().message);
  PostNotice(*app_, "assets", NoticeLevel::Error, "That did not work", ran.error().message);
}

void AssetsPanel::RebuildWhenStale() {
  Stamp now{.revision = library_.Revision(),
            .open_state = open_revision_,
            .kinds = kinds_,
            .grid = grid_,
            .search = search_.data(),
            .directory = directory_};
  if (stamp_ == now) {
    return;
  }
  const AssetSnapshot &snapshot = *library_.Snapshot();
  const bool filtered = !now.search.empty() || kinds_ != 0u;
  if (filtered && (!stamp_ || stamp_->revision != now.revision || stamp_->kinds != kinds_ ||
                   stamp_->search != now.search)) {
    passes_ = FilterFiles(snapshot.index, now.search, kinds_);
  }
  rows_.clear();
  cells_.clear();
  if (grid_) {
    // The root when the directory is gone.
    const u32 node = FindNode(snapshot.tree, directory_);
    if (node == 0u || snapshot.tree[node].file != kNoFile) {
      directory_.clear();
      now.directory.clear();
    }
    cells_ =
        GridNodes(snapshot.tree, directory_.empty() ? 0u : node, filtered ? &passes_ : nullptr);
  } else {
    rows_ = TreeRows(snapshot.tree, open_, filtered ? &passes_ : nullptr);
  }
  stamp_ = std::move(now);
}

void AssetsPanel::Open(const AssetNode &node) {
  if (node.file == kNoFile) {
    if (grid_) {
      directory_ = node.path;
    } else if (!open_.erase(node.path)) {
      open_.insert(node.path);
    }
    ++open_revision_;
  } else if (app_->Query<FileActions>()->OpenAsset(node.path)) {
    return;
  } else if (KindOfPath(node.path) == AssetKind::Code) {
    OpenInCodeEditor(node.path, false);
  } else {
    app_->Query<AssetPreview>()->Show(node.path);
  }
}

void AssetsPanel::OpenInCodeEditor(std::string_view virtual_path, bool is_dir) {
  if (!RequireCodeEditor(*app_)) {
    return;
  }
  auto *editor = app_->Query<CodeEditorService>();
  const ProjectManager &project = *app_->Query<ProjectManager>();
  const std::string path =
      is_dir ? project.DiskDirectory(virtual_path) : project.DiskPath(virtual_path);
  if (path.empty()) {
    PostNotice(*app_, "assets", NoticeLevel::Error, "Cannot open in code editor",
               "It is only inside a .zip pack.");
    return;
  }
  const VoidResult opened =
      is_dir ? editor->OpenProject(path) : editor->OpenFile(project.Root(), path);
  if (!opened) {
    PostNotice(*app_, "assets", NoticeLevel::Error, "Cannot open in code editor",
               opened.error().message);
  }
}

void AssetsPanel::ShowOnDisk(const AssetNode &node) {
  const ProjectManager &project = *app_->Query<ProjectManager>();
  const std::string path =
      node.file != kNoFile ? project.DiskPath(node.path) : project.DiskDirectory(node.path);
  const VoidResult shown = path.empty()
                               ? VoidResult(std::unexpected(Error{ErrorCategory::FileNotFound,
                                                                  "it is only inside a .zip pack"}))
                               : platform::ShowInFileManager(path);
  if (!shown) {
    PostNotice(*app_, "assets", NoticeLevel::Error, "That did not work", shown.error().message);
  }
}

void AssetsPanel::Interact(const AssetSnapshot &snapshot, const AssetNode &node) {
  const bool is_file = node.file != kNoFile;
  if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    selected_ = node.path;
    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
      Open(node);
    }
  }
  if (is_file && ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoHoldToOpenOthers)) {
    ImGui::SetDragDropPayload(kAssetPayload, node.path.c_str(), node.path.size() + 1u);
    ImGui::TextDisabled("%s", KindIcon(KindOfPath(node.path)));
    ImGui::SameLine();
    ImGui::TextUnformatted(node.Name().data(), node.Name().data() + node.Name().size());
    ImGui::EndDragDropSource();
  }
  if (is_file) {
    FileTooltip(snapshot, snapshot.index.files[node.file]);
  }
  if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
    selected_ = node.path;
  }
  if (ImGui::BeginPopupContextItem("##menu")) {
    if (is_file) {
      const AssetKind kind = KindOfPath(node.path);
      if ((kind == AssetKind::Scene || kind == AssetKind::Material ||
           kind == AssetKind::AnimGraph || kind == AssetKind::Code) &&
          ImGui::MenuItem(ICON_LC_FOLDER_OPEN "  Open")) {
        Open(node);
      }
      if (ImGui::MenuItem(ICON_LC_EYE "  Preview")) {
        app_->Query<AssetPreview>()->Show(node.path);
      }
      if (ImGui::MenuItem(ICON_LC_EXTERNAL_LINK "  Open in Code Editor")) {
        OpenInCodeEditor(node.path, false);
      }
    } else {
      DrawCreateMenu(node.path);
      ImGui::Separator();
      if (ImGui::MenuItem(ICON_LC_EXTERNAL_LINK "  Open Folder in Code Editor")) {
        OpenInCodeEditor(node.path, true);
      }
    }
    if (ImGui::MenuItem(ICON_LC_COPY "  Copy path")) {
      ImGui::SetClipboardText(node.path.c_str());
    }
    ImGui::Separator();
    if (ImGui::MenuItem(ICON_LC_PENCIL "  Rename...")) {
      RequestRename(node.path);
    }
    if (ImGui::MenuItem(ICON_LC_TRASH_2 "  Delete...")) {
      RequestDelete(node.path, !is_file);
    }
    if (ImGui::MenuItem(ICON_LC_FOLDER_SEARCH "  Show in File Manager")) {
      ShowOnDisk(node);
    }
    ImGui::EndPopup();
  }
}

void AssetsPanel::DrawFilter() {
  if (!ImGui::BeginPopup("##kinds")) {
    return;
  }
  for (u32 i = 0u; i < kAssetKindCount; ++i) {
    const auto kind = static_cast<AssetKind>(i);
    const std::string label = std::format("{}  {}", KindIcon(kind),
                                          kind == AssetKind::Other ? "Other" : AssetKindName(kind));
    ImGui::PushItemFlag(ImGuiItemFlags_AutoClosePopups, false);
    if (ImGui::MenuItem(label.c_str(), nullptr, (kinds_ & (1u << i)) != 0u)) {
      kinds_ ^= 1u << i;
    }
    ImGui::PopItemFlag();
  }
  ImGui::Separator();
  if (ImGui::MenuItem("Show all", nullptr, false, kinds_ != 0u)) {
    kinds_ = 0u;
  }
  ImGui::EndPopup();
}

void AssetsPanel::DrawToolbar() {
  const f32 gap = Px(2.0f);
  const f32 buttons = 3.0f * (ImGui::GetFrameHeight() + gap);
  ImGui::SetNextItemWidth(std::max(ImGui::GetContentRegionAvail().x - buttons, 1.0f));
  SearchField("##search", "Search", search_, ImGuiInputTextFlags_EscapeClearsAll);
  ImGui::SameLine(0.0f, gap);
  if (ToolButton("create", ICON_LC_PLUS, "Create folder or asset", false)) {
    ImGui::OpenPopup("##create_asset");
  }
  if (ImGui::BeginPopup("##create_asset")) {
    DrawCreateMenu(!grid_ && !selected_.empty() ? SelectedDirectory() : directory_);
    ImGui::EndPopup();
  }
  ImGui::SameLine(0.0f, gap);
  if (ToolButton("kinds", ICON_LC_LIST_FILTER, "Kinds of files to show", kinds_ != 0u)) {
    ImGui::OpenPopup("##kinds");
  }
  DrawFilter();
  ImGui::SameLine(0.0f, gap);
  if (ToolButton("layout", grid_ ? ICON_LC_LIST_TREE : ICON_LC_LAYOUT_GRID,
                 grid_ ? "Show as a tree" : "Show as a grid", false)) {
    grid_ = !grid_;
    // The grid starts with the selected directory, or the one of the selected file.
    if (grid_ && !selected_.empty()) {
      directory_ = SelectedDirectory();
    }
  }
}

void AssetsPanel::DrawEmpty() {
  if (const auto *service = app_->Query<ThemeService>())
    EmptyState(service->Current(), ICON_LC_FOLDER, "No project is open",
               "A project is a folder with the scenes and assets of a game.", nullptr, Px(80.0f));
  ImGui::Dummy(ImVec2(0.0f, Px(4.0f)));
  const CommandRegistry &commands = *app_->Query<CommandRegistry>();
  const ImVec2 wide(ImGui::GetContentRegionAvail().x, Px(30.0f));
  ImGui::BeginDisabled(!commands.IsEnabled(*app_, "project.open"));
  if (ImGui::Button(ICON_LC_FOLDER_OPEN "  Open project...", wide)) {
    Run("project.open");
  }
  if (ImGui::Button(ICON_LC_PLUS "  New project...", wide)) {
    Run("project.new");
  }
  ImGui::EndDisabled();

  FileActions &files = *app_->Query<FileActions>();
  if (files.RecentProjects().empty()) {
    return;
  }
  ImGui::Dummy(ImVec2(0.0f, Px(8.0f)));
  ImGui::TextDisabled("Recent");
  std::string chosen;
  for (const std::string &directory : files.RecentProjects()) {
    const std::string name = directory.substr(directory.find_last_of("/\\") + 1u);
    ImGui::PushID(directory.c_str());
    if (ImGui::Selectable(std::format("{}  {}", ICON_LC_FOLDER, name).c_str())) {
      chosen = directory;
    }
    ImGui::SetItemTooltip("%s", directory.c_str());
    ImGui::PopID();
  }
  if (!chosen.empty()) {
    files.OpenProject(std::move(chosen));
  }
}

void AssetsPanel::DrawRow(const AssetSnapshot &snapshot, const AssetRow &row) {
  const AssetNode &node = snapshot.tree[row.node];
  const bool is_file = node.file != kNoFile;
  const bool filtered = search_[0] != '\0' || kinds_ != 0u;
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  const f32 height = Px(kRowHeight);
  const ImVec2 min = ImGui::GetCursorScreenPos();
  const ImVec2 max(min.x + std::max(ImGui::GetContentRegionAvail().x, 1.0f), min.y + height);
  const f32 arrow = min.x + static_cast<f32>(row.depth) * Px(kIndent);

  ImGui::PushID(static_cast<int>(row.node));
  ImGui::InvisibleButton("##row", ImVec2(max.x - min.x, height));
  const ImGuiID row_id = ImGui::GetItemID();
  const bool hovered = ImGui::IsItemHovered();
  const f32 mouse = ImGui::GetIO().MousePos.x;
  const bool over_arrow =
      !is_file && !filtered && mouse >= arrow && mouse < arrow + Px(kArrowWidth);
  if (over_arrow && ImGui::IsItemClicked()) {
    Open(node);
  } else {
    Interact(snapshot, node);
  }
  const bool selected = selected_ == node.path;
  const f32 hover_t = HoverFade(row_id, hovered);
  const f32 sel_t = SelectFade(row_id, selected);
  Highlight(draw_list, min, max, hover_t, sel_t);
  if (const auto *theme_svc = app_->Query<ThemeService>()) {
    const ThemeTokens &theme = theme_svc->Current();
    if (sel_t > 0.01f) {
      DrawSelectionAccentBar(draw_list, min, max, theme, sel_t, ImGui::GetStyle().FontScaleMain);
    }
    if (row.depth > 0u) {
      DrawTreeIndentGuides(draw_list, min.x, Px(kIndent), row.depth, min.y, max.y, theme);
    }
  }

  const ImU32 muted = ImGui::GetColorU32(ImGuiCol_TextDisabled);
  const bool open = filtered || open_.contains(node.path);
  if (!is_file) {
    Glyph(draw_list, ImVec2(arrow, min.y), ImVec2(Px(kArrowWidth), height), muted,
          open ? ICON_LC_CHEVRON_DOWN : ICON_LC_CHEVRON_RIGHT);
  }
  const f32 icon = arrow + Px(kArrowWidth);
  Glyph(draw_list, ImVec2(icon, min.y), ImVec2(Px(kIconWidth), height), muted,
        is_file ? KindIcon(snapshot.index.files[node.file].kind)
                : (open ? ICON_LC_FOLDER_OPEN : ICON_LC_FOLDER));

  const f32 text = icon + Px(kIconWidth) + Px(2.0f);
  const f32 y = std::floor(min.y + (height - ImGui::GetFontSize()) * 0.5f);
  f32 end = max.x - Px(6.0f);
  if (is_file) {
    // The pack on the right, as far as it leaves the name most of the line.
    const AssetFile &file = snapshot.index.files[node.file];
    const std::string pack = Fit(snapshot.index.packs[file.packs.back()].manifest.id,
                                 0.34f * std::max(end - text, 0.0f));
    const f32 pack_left = end - ImGui::CalcTextSize(pack.c_str()).x;
    draw_list.AddText(ImVec2(std::floor(pack_left), y), muted, pack.c_str());
    end = pack_left - Px(6.0f);
    if (const AssetMark mark = MarkOf(file); mark != AssetMark::None) {
      const f32 side = ImGui::GetFontSize();
      draw_list.AddText(ImVec2(std::floor(end - side), y), ImGui::GetColorU32(ImGuiCol_CheckMark),
                        MarkIcon(mark));
      end -= side + Px(6.0f);
    }
  }
  const std::string name = Fit(node.Name(), std::max(end - text, 0.0f));
  draw_list.AddText(ImVec2(text, y), ImGui::GetColorU32(ImGuiCol_Text), name.c_str());
  ImGui::PopID();
}

void AssetsPanel::DrawTree() {
  const std::shared_ptr<const AssetSnapshot> snapshot = library_.Snapshot();
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, Px(1.0f)));
  ImGuiListClipper clipper;
  clipper.Begin(static_cast<int>(rows_.size()), Px(kRowHeight) + Px(1.0f));
  while (clipper.Step()) {
    for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
      DrawRow(*snapshot, rows_[static_cast<size_t>(i)]);
    }
  }
  ImGui::PopStyleVar();
}

void AssetsPanel::DrawBreadcrumbs() {
  std::optional<std::string> chosen;
  const auto crumb = [&](const char *label, std::string path) {
    ImGui::PushID(path.c_str());
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(Px(4.0f), Px(2.0f)));
    if (ImGui::Button(label)) {
      chosen = std::move(path);
    }
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    ImGui::PopID();
  };
  crumb(ICON_LC_HOUSE, {});
  const f32 right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  for (size_t at = 0u; at < directory_.size();) {
    size_t end = directory_.find('/', at);
    end = end == std::string::npos ? directory_.size() : end;
    const std::string name = directory_.substr(at, end - at);
    ImGui::SameLine(0.0f, 0.0f);
    const f32 width = ImGui::CalcTextSize(name.c_str()).x + ImGui::GetFontSize() + Px(8.0f);
    if (ImGui::GetCursorScreenPos().x + width > right) {
      ImGui::NewLine();
    }
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, Px(2.0f)));
    ImGui::AlignTextToFramePadding();
    ImGui::PopStyleVar();
    ImGui::TextDisabled("%s", ICON_LC_CHEVRON_RIGHT);
    ImGui::SameLine(0.0f, 0.0f);
    crumb(name.c_str(), directory_.substr(0u, end));
    at = end + 1u;
  }
  if (chosen) {
    directory_ = std::move(*chosen);
  }
}

void AssetsPanel::DrawCell(const AssetSnapshot &snapshot, const AssetNode &node, f32 width,
                           f32 height) {
  const bool is_file = node.file != kNoFile;
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  const ImVec2 min = ImGui::GetCursorScreenPos();
  const ImVec2 max(min.x + width, min.y + height);
  const f32 rounding = ImGui::GetStyle().FrameRounding;
  ImGui::PushID(node.path.c_str());
  ImGui::InvisibleButton("##cell", ImVec2(width, height));
  const ImGuiID cell_id = ImGui::GetItemID();
  const bool hovered = ImGui::IsItemHovered();
  Interact(snapshot, node);
  const bool selected = selected_ == node.path;
  const f32 hover_t = HoverFade(cell_id, hovered);
  const f32 sel_t = SelectFade(cell_id, selected);
  Highlight(draw_list, min, max, hover_t, sel_t);
  if (sel_t > 0.01f) {
    if (const auto *theme_svc = app_->Query<ThemeService>()) {
      draw_list.AddRect(min, max, WithAlphaU32(theme_svc->Current().colors.accent, 0.45f * sel_t),
                        rounding);
    }
  }

  const f32 inset = Px(kCellInset);
  const f32 side = width - 2.0f * inset;
  const ImVec2 at(min.x + inset, min.y + inset);
  const AssetFile *file = is_file ? &snapshot.index.files[node.file] : nullptr;
  const auto image = file != nullptr ? thumbnails_.Want(snapshot, *file) : std::nullopt;
  if (image) {
    const f32 scale = side / static_cast<f32>(std::max(image->width, image->height));
    // A picture smaller than the cell is not blown up beyond twice its size.
    const f32 used = std::min(scale, 2.0f);
    const ImVec2 size(std::max(std::floor(static_cast<f32>(image->width) * used), 1.0f),
                      std::max(std::floor(static_cast<f32>(image->height) * used), 1.0f));
    const ImVec2 corner(std::floor(at.x + 0.5f * (side - size.x)),
                        std::floor(at.y + 0.5f * (side - size.y)));
    draw_list.AddImageRounded(static_cast<ImTextureID>(image->slot), corner,
                              ImVec2(corner.x + size.x, corner.y + size.y), ImVec2(0.0f, 0.0f),
                              ImVec2(1.0f, 1.0f), IM_COL32_WHITE, rounding);
  } else {
    if (is_file) {
      draw_list.AddRectFilled(at, ImVec2(at.x + side, at.y + side),
                              ImGui::GetColorU32(ImGuiCol_FrameBg), rounding);
    }
    PushTextSize(kLargeText);
    Glyph(draw_list, at, ImVec2(side, side), ImGui::GetColorU32(ImGuiCol_TextDisabled),
          is_file ? KindIcon(file->kind) : ICON_LC_FOLDER);
    ImGui::PopFont();
  }
  if (file != nullptr && MarkOf(*file) != AssetMark::None) {
    const f32 badge = ImGui::GetFontSize() + Px(6.0f);
    const ImVec2 corner(at.x + side - badge - Px(2.0f), at.y + Px(2.0f));
    draw_list.AddRectFilled(corner, ImVec2(corner.x + badge, corner.y + badge),
                            ImGui::GetColorU32(ImGuiCol_PopupBg), rounding);
    Glyph(draw_list, corner, ImVec2(badge, badge), ImGui::GetColorU32(ImGuiCol_CheckMark),
          MarkIcon(MarkOf(*file)));
  }
  const std::string name = Fit(node.Name(), side);
  const f32 text = std::floor(min.x + 0.5f * (width - ImGui::CalcTextSize(name.c_str()).x));
  draw_list.AddText(ImVec2(text, at.y + side + Px(4.0f)), ImGui::GetColorU32(ImGuiCol_Text),
                    name.c_str());
  ImGui::PopID();
}

void AssetsPanel::DrawGrid() {
  const std::shared_ptr<const AssetSnapshot> snapshot = library_.Snapshot();
  const f32 available = std::max(ImGui::GetContentRegionAvail().x, 1.0f);
  const int columns = std::max(static_cast<int>(available / Px(kCellWidth)), 1);
  const f32 width = std::floor(available / static_cast<f32>(columns));
  const f32 height = width + ImGui::GetFontSize() + Px(4.0f);
  const int count = static_cast<int>(cells_.size());
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, Px(2.0f)));
  ImGuiListClipper clipper;
  clipper.Begin((count + columns - 1) / columns, height + Px(2.0f));
  while (clipper.Step()) {
    for (int line = clipper.DisplayStart; line < clipper.DisplayEnd; ++line) {
      const int end = std::min((line + 1) * columns, count);
      for (int i = line * columns; i < end; ++i) {
        if (i > line * columns) {
          ImGui::SameLine(0.0f, 0.0f);
        }
        DrawCell(*snapshot, snapshot->tree[cells_[static_cast<size_t>(i)]], width, height);
      }
    }
  }
  ImGui::PopStyleVar();
}

void AssetsPanel::Draw(UiFrame &ui) {
  app_ = &ui.GetApp();
  if (!app_->Query<ProjectManager>()->IsOpen()) {
    DrawEmpty();
    return;
  }
  DrawToolbar();
  if (!library_.Error().empty()) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(ICON_LC_TRIANGLE_ALERT);
    ImGui::SameLine();
    ImGui::TextDisabled("%s", library_.Error().c_str());
    ImGui::PopTextWrapPos();
  }
  if (library_.IsLoading()) {
    ImGui::TextDisabled("Reading the project...");
    return;
  }
  RebuildWhenStale();
  if (grid_ && search_[0] == '\0' && kinds_ == 0u) {
    DrawBreadcrumbs();
    RebuildWhenStale();
  }
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
  const bool visible = ImGui::BeginChild("##files");
  ImGui::PopStyleVar();
  if (visible) {
    if (rows_.empty() && cells_.empty()) {
      const bool filtered = search_[0] != '\0' || kinds_ != 0u;
      ImGui::TextDisabled("%s", filtered ? "No file matches" : "This folder is empty");
    } else if (grid_) {
      DrawGrid();
    } else {
      DrawTree();
    }
    if (ImGui::BeginPopupContextWindow("##files_bg", ImGuiPopupFlags_MouseButtonRight |
                                                         ImGuiPopupFlags_NoOpenOverItems)) {
      DrawCreateMenu(grid_ ? directory_ : std::string_view());
      ImGui::EndPopup();
    }
  }
  ImGui::EndChild();
  DrawModals();
}

void AssetsPanel::RequestCreate(size_t what, std::string_view dir) {
  const NewAsset &asset = kNewAssets[what];
  creating_ = what;
  std::string path(dir);
  if (path.empty()) {
    path = asset.IsFolder() ? std::string(ProjectConfig::kAssetsRoot)
                            : app_->Query<ProjectManager>()->Config().AssetDirectory(asset.kind);
  }
  SetModalInput(path + "/" + asset.name);
  open_create_modal_ = true;
}

void AssetsPanel::SetModalInput(std::string_view text) {
  modal_input_.fill('\0');
  std::copy_n(text.data(), std::min(text.size(), modal_input_.size() - 1u), modal_input_.data());
}

void AssetsPanel::RequestRename(std::string_view path) {
  modal_target_.assign(path);
  SetModalInput(path);
  open_rename_modal_ = true;
}

void AssetsPanel::RequestDelete(std::string_view path, bool is_dir) {
  modal_target_.assign(path);
  delete_is_dir_ = is_dir;
  const Result<std::vector<std::string>> users =
      FindAssetUsers(*app_->Query<ProjectManager>(), *app_->Query<serialize::TypeRegistry>(), path);
  delete_users_ = users ? *users : std::vector<std::string>{};
  delete_unsaved_.clear();
  for (const UnsavedDocument &document : app_->Query<UnsavedChanges>()->Documents()) {
    if (document.is_dirty()) {
      delete_unsaved_.push_back(document.title());
    }
  }
  open_delete_modal_ = true;
}

void AssetsPanel::DrawCreateMenu(std::string_view dir) {
  for (size_t i = 0u; i < kNewAssets.size(); ++i) {
    if (ImGui::MenuItem(kNewAssets[i].menu)) {
      RequestCreate(i, dir);
    }
  }
  ImGui::Separator();
  if (ImGui::MenuItem(ICON_LC_PUZZLE "  New Module...")) {
    Run("code.new_module");
  }
  const auto *hooks = app_->Query<AssetHooks>();
  if (ImGui::MenuItem(ICON_LC_FILE_CODE_2 "  New C++ File...", nullptr, false,
                      hooks->open_new_cpp_file != nullptr)) {
    hooks->open_new_cpp_file(std::string(dir));
  }
}

void AssetsPanel::Rename(std::string from, std::string to) {
  if (from == to) {
    return;
  }
  // Open documents hold paths too, and saving one later must not bring the old ones back.
  app_->Query<UnsavedChanges>()->GuardRename(
      [this, app = app_, from = std::move(from), to = std::move(to)] {
        const auto post = [app](NoticeLevel level, std::string title, std::string text) {
          PostNotice(*app, "assets", level, std::move(title), std::move(text));
        };
        const Result<AssetRename> renamed = RenameAsset(
            *app->Query<ProjectManager>(), *app->Query<serialize::TypeRegistry>(), from, to);
        library_.Refresh();
        if (!renamed) {
          post(NoticeLevel::Error, "Could not rename asset", renamed.error().message);
          open_rename_modal_ = true; // with the path as it was typed
          return;
        }
        selected_ = to;
        FollowRename(*renamed);
        app->Query<UnsavedChanges>()->Renamed(*renamed);
        if (!renamed->warnings.empty()) {
          std::string text;
          for (const std::string &warning : renamed->warnings) {
            text += (text.empty() ? "" : "\n") + warning;
          }
          post(NoticeLevel::Warning, "Some references were not checked", std::move(text));
        } else if (!renamed->rewritten.empty()) {
          post(NoticeLevel::Info, "Updated references",
               std::format("Rewrote {} file(s).", renamed->rewritten.size()));
        }
      });
}

void AssetsPanel::FollowRename(const AssetRename &rename) {
  std::unordered_set<std::string> open;
  for (const std::string &directory : open_) {
    open.insert(rename.NewPath(directory));
  }
  open_ = std::move(open);
  directory_ = rename.NewPath(directory_);
  ++open_revision_;
}

void AssetsPanel::DrawModals() {
  const ProjectManager &project = *app_->Query<ProjectManager>();

  if (std::exchange(open_create_modal_, false)) {
    ImGui::OpenPopup("Create Asset");
  }
  if (ImGui::BeginPopupModal("Create Asset", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    const NewAsset &asset = kNewAssets[creating_];
    ImGui::TextUnformatted(asset.label);
    if (!asset.IsFolder()) {
      ImGui::TextDisabled("Default directory: %s/",
                          project.Config().AssetDirectory(asset.kind).c_str());
    }
    if (ImGui::IsWindowAppearing()) {
      ImGui::SetKeyboardFocusHere();
    }
    const bool enter = ImGui::InputText("##create_path", modal_input_.data(), modal_input_.size(),
                                        ImGuiInputTextFlags_EnterReturnsTrue);
    const bool confirm = ImGui::Button("Create") || enter;
    ImGui::SameLine();
    if (ImGui::Button("Cancel")) {
      ImGui::CloseCurrentPopup();
    }
    if (confirm) {
      const std::string path =
          asset.IsFolder()
              ? std::string(modal_input_.data())
              : project.Config().ResolveAssetPath(asset.kind, modal_input_.data(), asset.suffix);
      const VoidResult res = asset.create(project, path);
      if (!res) {
        PostNotice(*app_, "assets", NoticeLevel::Error, "Could not create asset",
                   res.error().message);
      } else {
        library_.Refresh();
        selected_ = path;
        if (!asset.IsFolder()) {
          (void)app_->Query<FileActions>()->OpenAsset(path);
        }
        ImGui::CloseCurrentPopup();
      }
    }
    ImGui::EndPopup();
  }

  if (std::exchange(open_rename_modal_, false)) {
    ImGui::OpenPopup("Rename Asset");
  }
  if (ImGui::BeginPopupModal("Rename Asset", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::Text("New path for '%s':", modal_target_.c_str());
    if (ImGui::IsWindowAppearing()) {
      ImGui::SetKeyboardFocusHere();
    }
    const bool enter = ImGui::InputText("##rename_path", modal_input_.data(), modal_input_.size(),
                                        ImGuiInputTextFlags_EnterReturnsTrue);
    const bool confirm = ImGui::Button("Rename") || enter;
    ImGui::SameLine();
    if (ImGui::Button("Cancel")) {
      ImGui::CloseCurrentPopup();
    }
    if (confirm) {
      Rename(modal_target_, modal_input_.data());
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }

  if (std::exchange(open_delete_modal_, false)) {
    ImGui::OpenPopup("Delete Asset");
  }
  if (ImGui::BeginPopupModal("Delete Asset", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    const ThemeTokens &theme = app_->Query<ThemeService>()->Current();
    ImGui::Text("Delete '%s'?", modal_target_.c_str());
    if (delete_is_dir_) {
      ImGui::TextColored(ToImVec4(theme.colors.warning),
                         "This removes the folder and all files inside it.");
    }
    if (!delete_users_.empty()) {
      ImGui::Spacing();
      ImGui::TextUnformatted("These files use it:");
      const size_t shown = std::min(delete_users_.size(), kMostUsersShown);
      for (size_t i = 0u; i < shown; ++i) {
        ImGui::BulletText("%s", delete_users_[i].c_str());
      }
      if (shown < delete_users_.size()) {
        ImGui::BulletText("and %zu more", delete_users_.size() - shown);
      }
    }
    for (const std::string &title : delete_unsaved_) {
      ImGui::TextDisabled("'%s' has unsaved changes, which were not searched.", title.c_str());
    }
    ImGui::Spacing();
    ImGui::TextDisabled("It is moved to .editor/trash in the project.");
    if (ImGui::Button("Delete")) {
      const Result<std::string> moved = DeleteAsset(project, modal_target_);
      if (!moved) {
        PostNotice(*app_, "assets", NoticeLevel::Error, "Could not delete asset",
                   moved.error().message);
      } else {
        PostNotice(*app_, "assets", NoticeLevel::Info, "Moved to the trash", *moved);
        library_.Refresh();
        if (selected_ == modal_target_) {
          selected_.clear();
        }
        ImGui::CloseCurrentPopup();
      }
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel")) {
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
}

} // namespace mosaic::editor
