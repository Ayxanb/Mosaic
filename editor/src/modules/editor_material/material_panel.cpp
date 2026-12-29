#include "modules/editor_material/material_panel.hpp"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <format>
#include <type_traits>
#include <utility>

#include <IconsLucide.h>
#include <glm/gtc/color_space.hpp>

#include <mosaic/app/app.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/gfx_3d/mesh_assets.hpp>

#include "modules/editor_core/asset_drag.hpp"
#include "modules/editor_core/asset_hooks.hpp"
#include "modules/editor_core/asset_list.hpp"
#include "modules/editor_core/entity_directory.hpp"
#include "modules/editor_core/fuzzy_match.hpp"
#include "modules/editor_core/notifications.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/selection.hpp"
#include "modules/editor_core/unsaved_changes.hpp"
#include "node_graph/graph_canvas.hpp"
#include "node_graph/graph_widgets.hpp"
#include "modules/editor_theme/search_field.hpp"
#include "modules/editor_theme/theme_service.hpp"

namespace mosaic::editor {

namespace {

constexpr const char *kFilePopup = "##material_files";
constexpr const char *kAddTexPopup = "##material_add_tex";
constexpr f32 kFieldsWidth = 300.0f;
constexpr f32 kMaterialWidth = NodeMetrics::kWidth + 24.0f;
constexpr f32 kImageSide = 72.0f;
constexpr std::array kBlendNames{"Opaque", "Alpha clip", "Alpha blend", "Additive"};

[[nodiscard]] std::string FileName(std::string_view path) {
  return std::string(path.substr(path.rfind('/') + 1u));
}

// "alpha_cutoff" reads "Alpha cutoff".
[[nodiscard]] std::string LabelOf(std::string_view name, const FieldMeta &meta) {
  std::string label(meta.label.empty() ? name : meta.label);
  std::ranges::replace(label, '_', ' ');
  if (!label.empty() && label.front() >= 'a' && label.front() <= 'z') {
    label.front() = static_cast<char>(label.front() - 32);
  }
  return label;
}

[[nodiscard]] glm::vec4 SlotColor(const ThemeTokens &theme, SlotType type) noexcept {
  switch (type) {
  case SlotType::Color:
    return theme.colors.warning;
  case SlotType::Normal:
    return theme.colors.accent;
  case SlotType::Data:
    return theme.colors.success;
  case SlotType::Height:
    break;
  }
  return theme.colors.text_muted;
}

[[nodiscard]] glm::vec2 MaterialExtent() noexcept {
  return {kMaterialWidth, NodeMetrics::kTitle +
                              NodeMetrics::kRow * static_cast<f32>(kMaterialSlots.size()) +
                              NodeMetrics::kBottom};
}

} // namespace

MaterialPanel::MaterialPanel(App &app) : app_(app) {
  const auto has_selection = [this](App &) {
    return document_.IsOpen() && canvas_.IsFocused() &&
           (!canvas_.SelectedNodes().empty() || !canvas_.SelectedLinks().empty());
  };
  focused_commands_ = {
      {.id = "edit.undo",
       .enabled = [this](App &) { return document_.History().CanUndo(); },
       .run = [this](App &) { return document_.History().Undo(); }},
      {.id = "edit.redo",
       .enabled = [this](App &) { return document_.History().CanRedo(); },
       .run = [this](App &) { return document_.History().Redo(); }},
      {.id = "scene.save",
       .enabled = [this](App &) { return document_.IsOpen(); },
       .run = [this](App &) { return Save(); }},
      {.id = "edit.delete",
       .enabled = has_selection,
       .run = [this](App &) -> VoidResult {
         DeleteSelection();
         return {};
       }},
      {.id = "viewport.focus",
       .enabled = [this](App &) { return document_.IsOpen() && canvas_.IsFocused(); },
       .run = [this](App &) -> VoidResult {
         canvas_.Frame();
         return {};
       }}};
}

void MaterialPanel::Report(const char *title, const VoidResult &result) const {
  if (result) {
    return;
  }
  if (auto *notices = app_.Query<Notifications>()) {
    notices->Post("material", NoticeLevel::Error, title, result.error().message);
  }
}

std::string MaterialPanel::OfSelected() const {
  const EditId id = app_.Query<SelectionService>()->Primary();
  ecs::World &world = app_.Query<SceneDocument>()->World();
  const ecs::Entity entity = app_.Query<EntityDirectory>()->Resolve(id);
  if (!world.IsValid(entity)) {
    return {};
  }
  const auto *mesh = world.TryGetConst<ecs::MeshAssetComponent>(entity);
  return mesh != nullptr ? mesh->material.path : std::string{};
}

void MaterialPanel::ShowPanel() {
  if (visible_) {
    return;
  }
  auto &commands = *app_.Query<CommandRegistry>();
  if (commands.Find("workspace.lookdev") != nullptr) {
    Report("The workspace cannot be shown", commands.Run(app_, "workspace.lookdev"));
  }
}

void MaterialPanel::Start(std::string path, bool create) {
  app_.Query<UnsavedChanges>()->Guard({kId}, [this, path = std::move(path), create] {
    const ProjectManager &project = *app_.Query<ProjectManager>();
    const VoidResult started =
        create ? document_.Create(project, path) : document_.Open(project, path);
    Report(create ? "The material cannot be created" : "The material cannot be opened", started);
  });
}

void MaterialPanel::Open(std::string path) {
  ShowPanel();
  if (path != document_.Path()) {
    Start(std::move(path), false);
  }
}

void MaterialPanel::New() {
  const ProjectManager &project = *app_.Query<ProjectManager>();
  std::string path = project.Config().NextAvailableAssetPath(
      project, AssetKind::Material, "material", MaterialDocument::kExtension);
  ShowPanel();
  Start(std::move(path), true);
}

void MaterialPanel::Renamed(const AssetRename &rename) {
  const std::string path = rename.NewPath(document_.Path());
  if (document_.IsOpen() && (path != document_.Path() || document_.IsDirty() ||
                             std::ranges::contains(rename.rewritten, path))) {
    Report("The material cannot be opened again",
           document_.Open(*app_.Query<ProjectManager>(), path));
  }
}

VoidResult MaterialPanel::Save() {
  const ProjectManager &project = *app_.Query<ProjectManager>();
  MOSAIC_TRY(document_.Save(project));
  const auto read = gfx_3d::LoadMaterialAsset(project.Content(), document_.Path());
  auto *notices = app_.Query<Notifications>();
  if (notices != nullptr && read && !(*read == document_.Content().asset)) {
    notices->Post("material", NoticeLevel::Warning, "A mod overrides some of these values",
                  "They are saved in the project, but what the mod says is used.");
  }
  return {};
}

void MaterialPanel::Edit(const char *label,
                         const std::function<VoidResult(MaterialContent &)> &change,
                         u64 merge_key) {
  Report("The material was not changed", document_.Edit(label, change, merge_key));
}

void MaterialPanel::Preview() {
  auto *meshes = app_.Query<gfx_3d::MeshAssets>();
  if (meshes == nullptr) {
    return;
  }
  // Saved, undone to the file's values, or given up: the file says what is drawn again.
  if (!previewed_.empty() && (!document_.IsDirty() || previewed_ != document_.Path())) {
    meshes->Reload(previewed_);
    previewed_.clear();
    previewed_rev_ = 0u;
  }
  if (document_.IsDirty()) {
    const u64 rev = document_.History().Revision();
    if (previewed_ != document_.Path() || previewed_rev_ != rev ||
        previewed_changes_ != change_count_) {
      previewed_ = document_.Path();
      previewed_rev_ = rev;
      previewed_changes_ = change_count_;
      if (const VoidResult set = meshes->SetMaterial(previewed_, document_.Content().asset); !set) {
        Report("The material cannot be shown", set);
      }
    }
  }
}

// Takes over what another program writes, as long as nothing here would be lost.
void MaterialPanel::FollowFile() {
  const auto *list = app_.Query<AssetList>();
  if (list == nullptr || list->change_count == change_count_) {
    return;
  }
  change_count_ = list->change_count;
  const bool wildcard =
      std::ranges::find(list->changed, std::string_view("*")) != list->changed.end();
  if (!document_.IsOpen() || document_.IsDirty() ||
      (!wildcard && std::ranges::find(list->changed, document_.Path()) == list->changed.end())) {
    return;
  }
  const ProjectManager &project = *app_.Query<ProjectManager>();
  const auto read = gfx_3d::LoadMaterialAsset(project.Content(), document_.Path());
  if (read && !(*read == document_.Content().asset)) {
    const std::string path = document_.Path();
    Report("The material cannot be read again", document_.Open(project, path));
  }
}

void MaterialPanel::Update() {
  const std::string &root = app_.Query<ProjectManager>()->Root();
  if (root != root_) {
    // The user was asked about changes before the project was closed.
    document_.Close();
    previewed_.clear();
    root_ = root;
  }
  const bool became_visible = !visible_ && drawn_;
  visible_ = std::exchange(drawn_, false);
  if (!visible_) {
    focused_ = false;
  } else if (became_visible && !document_.IsOpen() && app_.Query<ProjectManager>()->IsOpen()) {
    // Auto-bind the selected entity's material when entering Lookdev.
    const std::string selected_mat = OfSelected();
    if (!selected_mat.empty()) {
      Start(selected_mat, false);
    }
  }
  FollowFile();
  Preview();
  auto &commands = *app_.Query<CommandRegistry>();
  if (focused_ && document_.IsOpen()) {
    commands.SetFocused(this, focused_commands_);
    holds_commands_ = true;
  } else if (std::exchange(holds_commands_, false)) {
    commands.ClearFocused(this);
  }
}

void MaterialPanel::Draw() {
  drawn_ = true;
  scale_ = ImGui::GetStyle().FontScaleMain;
  const bool in_front = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
  focused_ = in_front || (focused_ && ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId |
                                                                 ImGuiPopupFlags_AnyPopupLevel));
  if (!app_.Query<ProjectManager>()->IsOpen()) {
    ImGui::TextDisabled("Open a project to edit its materials.");
    return;
  }
  // Whatever comes with one press of the mouse is one step, and nothing after it.
  if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    document_.History().Seal();
  }
  if (!document_.IsOpen()) {
    DrawEmptyState();
    AcceptDrop();
    return;
  }

  DrawFileBar();
  if (!document_.IsOpen()) {
    return;
  }
  const ImVec2 room = ImGui::GetContentRegionAvail();
  const f32 fields = std::min(Px(kFieldsWidth), std::floor(room.x * 0.45f));
  if (shown_layout_ != document_.LayoutRevision()) {
    canvas_.Reset();
    shown_layout_ = document_.LayoutRevision();
  }
  if (shown_path_ != document_.Path()) {
    shown_path_ = document_.Path();
    canvas_.Frame();
  }
  const ThemeTokens &theme = app_.Query<ThemeService>()->Current();
  if (ImGui::BeginChild("canvas", {room.x - fields - ImGui::GetStyle().ItemSpacing.x, 0.0f},
                        ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground)) {
    DrawGraph(theme);
    if (canvas_.IsFocused() && !ImGui::GetIO().WantTextInput &&
        (ImGui::IsKeyPressed(ImGuiKey_Tab, false) ||
         (ImGui::GetIO().KeyShift && ImGui::IsKeyPressed(ImGuiKey_A, false)))) {
      OpenAddTexturePopup(canvas_.PointerPosition(), std::nullopt);
    }
  }
  ImGui::EndChild();
  DrawAddTexturePopup();
  ImGui::SameLine();
  if (ImGui::BeginChild("fields", {0.0f, 0.0f}, ImGuiChildFlags_None,
                        ImGuiWindowFlags_NoBackground)) {
    DrawValues(theme);
  }
  ImGui::EndChild();
}

void MaterialPanel::DrawEmptyState() {
  const f32 width = std::min(Px(460.0f), ImGui::GetContentRegionAvail().x);
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                       std::floor((ImGui::GetContentRegionAvail().x - width) * 0.5f));
  if (ImGui::BeginChild("files", {width, 0.0f}, ImGuiChildFlags_None,
                        ImGuiWindowFlags_NoBackground)) {
    ImGui::Dummy({0.0f, Px(18.0f)});
    ImGui::TextUnformatted(ICON_LC_PALETTE "  Lookdev Material Graph");
    ImGui::TextDisabled(
        "Open an existing material, create a new PBR graph, or drop a .mat.json here.");
    ImGui::Dummy({0.0f, Px(8.0f)});
    if (ImGui::Button(ICON_LC_PLUS "  New Material")) {
      New();
    }
    const std::string of_selected = OfSelected();
    if (!of_selected.empty()) {
      ImGui::SameLine();
      const std::string edit_label = std::format(ICON_LC_BOX "  Edit {}", FileName(of_selected));
      if (ImGui::Button(edit_label.c_str())) {
        Open(of_selected);
      }
    }
    ImGui::Dummy({0.0f, Px(10.0f)});
    DrawFileList();
  }
  ImGui::EndChild();
}

void MaterialPanel::DrawFileList() {
  const std::string of_selected = OfSelected();
  if (!of_selected.empty() && of_selected != document_.Path()) {
    if (ImGui::Selectable(
            std::format(ICON_LC_BOX "  {} (selected entity)", FileName(of_selected)).c_str())) {
      ImGui::CloseCurrentPopup();
      Open(of_selected);
    }
    ImGui::Separator();
  }
  if (focus_file_search_) {
    ImGui::SetKeyboardFocusHere();
    focus_file_search_ = false;
  }
  ImGui::SetNextItemWidth(-FLT_MIN);
  SearchField("##mat_filter", "Filter materials...", file_filter_);
  ImGui::Dummy({0.0f, Px(2.0f)});

  std::shared_ptr<const std::vector<std::string>> paths;
  if (const auto *kept = app_.Query<AssetList>()) {
    paths = kept->paths;
  }
  if (!paths) {
    if (auto files = app_.Query<ProjectManager>()->Files()) {
      paths = std::make_shared<const std::vector<std::string>>(std::move(*files));
    }
  }
  const std::string_view query(file_filter_.data());
  bool any_materials = false;
  bool any_shown = false;
  if (paths) {
    for (const std::string &path : *paths) {
      if (KindOfPath(path) != AssetKind::Material) {
        continue;
      }
      any_materials = true;
      if (!query.empty() && !FuzzyScore(query, path).has_value()) {
        continue;
      }
      any_shown = true;
      if (ImGui::Selectable(path.c_str(), path == document_.Path())) {
        file_filter_ = {};
        ImGui::CloseCurrentPopup();
        Open(path);
      }
    }
  }
  if (!any_materials) {
    ImGui::TextDisabled("The project has no materials yet.");
  } else if (!any_shown) {
    ImGui::TextDisabled("No materials match the filter.");
  }
  const ProjectManager &project = *app_.Query<ProjectManager>();
  const std::string mat_hint =
      project.Config().AssetDirectory(AssetKind::Material) + "/name.mat.json";
  ImGui::Separator();
  ImGui::SetNextItemWidth(Px(260.0f));
  const bool entered =
      ImGui::InputTextWithHint("##new", mat_hint.c_str(), new_path_.data(), new_path_.size(),
                               ImGuiInputTextFlags_EnterReturnsTrue);
  ImGui::SameLine();
  const bool pressed = ImGui::Button(ICON_LC_PLUS "  Create");
  if (entered || pressed) {
    if (new_path_[0] == '\0') {
      ImGui::CloseCurrentPopup();
      New();
    } else {
      std::string path = project.Config().ResolveAssetPath(AssetKind::Material, new_path_.data(),
                                                           MaterialDocument::kExtension);
      new_path_ = {};
      ImGui::CloseCurrentPopup();
      Start(std::move(path), true);
    }
  }
}

void MaterialPanel::OpenAddTexturePopup(glm::vec2 position, std::optional<u32> target_slot) {
  add_pos_ = glm::round(position);
  add_slot_ = target_slot;
  tex_filter_ = {};
  focus_tex_search_ = true;
  ImGui::OpenPopup(kAddTexPopup);
}

void MaterialPanel::DrawAddTexturePopup() {
  ImGui::SetNextWindowSizeConstraints(ImVec2(Px(280.0f), Px(160.0f)),
                                      ImVec2(Px(420.0f), Px(360.0f)));
  if (!ImGui::BeginPopup(kAddTexPopup)) {
    return;
  }
  if (add_slot_ && *add_slot_ < kMaterialSlots.size()) {
    ImGui::TextDisabled("Texture for %s", kMaterialSlots[*add_slot_].name.data());
  } else {
    ImGui::TextDisabled("Add Texture Node");
  }
  if (focus_tex_search_) {
    ImGui::SetKeyboardFocusHere();
    focus_tex_search_ = false;
  }
  ImGui::SetNextItemWidth(-FLT_MIN);
  const bool submit = SearchField("##tex_filter", "Filter textures...", tex_filter_,
                                  ImGuiInputTextFlags_EnterReturnsTrue);
  ImGui::Separator();

  std::shared_ptr<const std::vector<std::string>> paths;
  if (const auto *kept = app_.Query<AssetList>()) {
    paths = kept->paths;
  }
  if (!paths) {
    if (auto files = app_.Query<ProjectManager>()->Files()) {
      paths = std::make_shared<const std::vector<std::string>>(std::move(*files));
    }
  }
  const std::string_view query(tex_filter_.data());
  std::string chosen{};
  bool any_textures = false;
  bool any_shown = false;
  if (ImGui::BeginChild("##tex_list", ImVec2(0.0f, Px(220.0f)), ImGuiChildFlags_None,
                        ImGuiWindowFlags_NoBackground)) {
    if (paths) {
      for (const std::string &path : *paths) {
        if (KindOfPath(path) != AssetKind::Texture) {
          continue;
        }
        any_textures = true;
        if (!query.empty() && !FuzzyScore(query, path).has_value()) {
          continue;
        }
        if (submit && chosen.empty()) {
          chosen = path;
        }
        any_shown = true;
        if (ImGui::Selectable(path.c_str())) {
          chosen = path;
        }
      }
    }
    if (!any_textures) {
      ImGui::TextDisabled("No textures found in the project.");
    } else if (!any_shown) {
      ImGui::TextDisabled("No textures match the filter.");
    }
  }
  ImGui::EndChild();
  if (!chosen.empty()) {
    const std::optional<u32> slot = add_slot_;
    const glm::vec2 pos = add_pos_;
    Edit(slot ? "Add & Link Texture" : "Add Texture", [&](MaterialContent &content) -> VoidResult {
      const u32 index = AddTexture(content, chosen, pos);
      if (slot && *slot < kMaterialSlots.size()) {
        return LinkTexture(content, index, *slot);
      }
      return {};
    });
    add_slot_.reset();
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

void MaterialPanel::DrawFileBar() {
  const std::string label = FileName(document_.Path()) + "  " ICON_LC_CHEVRON_DOWN "###file";
  if (QuietButton(label.c_str(), document_.Path().c_str())) {
    file_filter_ = {};
    focus_file_search_ = true;
    ImGui::OpenPopup(kFilePopup);
  }
  if (ImGui::BeginPopup(kFilePopup)) {
    DrawFileList();
    ImGui::EndPopup();
  }
  ImGui::SameLine();
  if (QuietButton(ICON_LC_IMAGE_PLUS "  Add Texture", "Add a texture node (Tab or right-click)")) {
    OpenAddTexturePopup(document_.Content().material + glm::vec2(-260.0f, 0.0f), std::nullopt);
  }
  const std::string of_selected = OfSelected();
  if (!of_selected.empty() && of_selected != document_.Path()) {
    ImGui::SameLine();
    const std::string switch_label =
        std::format(ICON_LC_BOX "  Switch to {}", FileName(of_selected));
    if (QuietButton(switch_label.c_str(), of_selected.c_str())) {
      Open(of_selected);
    }
  }
  constexpr std::array kButtons{ICON_LC_UNDO_2 "  Revert", ICON_LC_SAVE "  Save", ICON_LC_X};
  f32 width = 0.0f;
  for (const char *button : kButtons) {
    width += ImGui::CalcTextSize(button, nullptr, true).x +
             2.0f * ImGui::GetStyle().FramePadding.x + ImGui::GetStyle().ItemSpacing.x;
  }
  ImGui::SameLine();
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                       std::max(ImGui::GetContentRegionAvail().x - width, 0.0f));
  ImGui::BeginDisabled(!document_.IsDirty());
  if (QuietButton(kButtons[0], "Go back to what the file holds")) {
    const std::string path = document_.Path();
    Report("The material cannot be read again",
           document_.Open(*app_.Query<ProjectManager>(), path));
  }
  ImGui::SameLine();
  if (QuietButton(kButtons[1])) {
    Report("The material was not saved", Save());
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (QuietButton(kButtons[2], "Close the material")) {
    app_.Query<UnsavedChanges>()->Guard({kId}, [this] { document_.Close(); });
  }
}

void MaterialPanel::DrawGraph(const ThemeTokens &theme) {
  const MaterialContent &content = document_.Content();
  const Assets &assets = app_.Query<ProjectManager>()->Content();
  const auto *hooks = app_.Query<AssetHooks>();
  canvas_.Begin(theme, scale_);
  std::array<GraphCanvas::Input, kMaterialSlots.size()> inputs{};
  for (size_t i = 0u; i < inputs.size(); ++i) {
    inputs[i] = {kMaterialSlots[i].name, !(content.asset.*kMaterialSlots[i].map).empty()};
  }
  canvas_.Add(GraphCanvas::Node{.id = 0u,
                                .position = content.material,
                                .size = MaterialExtent(),
                                .title = "Material",
                                .icon = ICON_LC_PALETTE,
                                .inputs = inputs,
                                .has_output = false,
                                .accent = theme.colors.accent});
  for (u32 i = 0u; i < content.textures.size(); ++i) {
    const TextureNode &texture = content.textures[i];
    const std::string name = FileName(texture.path);
    const bool there = assets.Exists(texture.path).value_or(false);
    const auto image =
        there && hooks && hooks->thumbnail ? hooks->thumbnail(texture.path) : std::nullopt;
    const std::string message = there ? std::string() : texture.path + " is not there";
    canvas_.Add(GraphCanvas::Node{
        .id = 1u + i,
        .position = texture.position,
        .size = {NodeMetrics::kWidth,
                 NodeMetrics::kTitle + NodeMetrics::kRow + kImageSide + NodeMetrics::kBottom},
        .title = "Texture",
        .icon = ICON_LC_IMAGE,
        .detail = name,
        .image = image ? static_cast<ImTextureID>(image->slot) : ImTextureID_Invalid,
        .image_side = kImageSide,
        .mark = there ? GraphCanvas::Mark::None : GraphCanvas::Mark::Warning,
        .message = message,
        .accent = theme.colors.warning});
  }
  for (u32 slot = 0u; slot < kMaterialSlots.size(); ++slot) {
    const std::string &path = content.asset.*kMaterialSlots[slot].map;
    const auto node = std::ranges::find(content.textures, path, &TextureNode::path);
    if (!path.empty() && node != content.textures.end()) {
      canvas_.Add(
          GraphCanvas::Link{.id = slot,
                            .source = 1u + static_cast<u32>(node - content.textures.begin()),
                            .target = 0u,
                            .input = slot,
                            .color = SlotColor(theme, kMaterialSlots[slot].type)});
    }
  }
  const GraphCanvas::Events events = canvas_.End();
  AcceptDrop();
  HandleEvents(events);
}

void MaterialPanel::AcceptDrop() {
  if (!ImGui::BeginDragDropTarget()) {
    return;
  }
  const ImGuiPayload *const peeked = ImGui::GetDragDropPayload();
  if (peeked != nullptr && peeked->IsDataType(kAssetPayload)) {
    const std::string_view path = static_cast<const char *>(peeked->Data);
    const AssetKind kind = KindOfPath(path);
    const bool texture = document_.IsOpen() && kind == AssetKind::Texture;
    if (!texture && kind != AssetKind::Material) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_NotAllowed);
    } else if (ImGui::AcceptDragDropPayload(kAssetPayload) != nullptr) {
      if (!texture) {
        Open(std::string(path));
      } else {
        const glm::vec2 material = document_.Content().material;
        const ImVec2 mouse = ImGui::GetMousePos();
        const ImVec2 min = canvas_.ToScreen(material + glm::vec2(0.0f, NodeMetrics::kTitle));
        const f32 row = (mouse.y - min.y) / Px(NodeMetrics::kRow);
        const bool on_slot = mouse.x >= min.x && mouse.x < min.x + Px(kMaterialWidth) &&
                             row >= 0.0f && row < static_cast<f32>(kMaterialSlots.size());
        Edit(on_slot ? "Link Texture" : "Add Texture", [&](MaterialContent &content) -> VoidResult {
          if (on_slot) {
            content.asset.*kMaterialSlots[static_cast<size_t>(row)].map = path;
            AddMissingNodes(content);
          } else {
            AddTexture(content, path, glm::round(canvas_.PointerPosition()));
          }
          return {};
        });
      }
    }
  }
  ImGui::EndDragDropTarget();
}

void MaterialPanel::HandleEvents(const GraphCanvas::Events &events) {
  // Pulling a link off and dropping it elsewhere is one step.
  constexpr u64 kRelink = 0x2u;
  if (events.detached) {
    Edit(
        "Unlink Texture",
        [&](MaterialContent &content) -> VoidResult {
          UnlinkSlot(content, *events.detached);
          return {};
        },
        kRelink);
  }
  if (events.connected) {
    const auto &[from, to] = *events.connected;
    if (from.node > 0u && to.node == 0u) {
      Edit(
          "Link Texture",
          [&](MaterialContent &content) { return LinkTexture(content, from.node - 1u, to.input); },
          kRelink);
    }
  }
  if (events.dropped) {
    // Dropping a wire pulled from a Material input slot spawns & links a Texture node.
    if (events.dropped->node == 0u && !events.dropped->is_output &&
        events.dropped->input < kMaterialSlots.size()) {
      OpenAddTexturePopup(canvas_.PointerPosition() + glm::vec2(-NodeMetrics::kWidth, -24.0f),
                          events.dropped->input);
    }
  }
  if (!events.cut_links.empty()) {
    Edit("Cut Texture Links", [&](MaterialContent &content) -> VoidResult {
      for (const u32 slot : events.cut_links) {
        UnlinkSlot(content, slot);
      }
      return {};
    });
  }
  if (events.delete_requested) {
    DeleteSelection();
  }
  if (events.menu) {
    OpenAddTexturePopup(*events.menu, std::nullopt);
  }
  if (!events.moved.empty()) {
    Edit("Move Nodes", [&](MaterialContent &content) -> VoidResult {
      for (const auto &[id, position] : events.moved) {
        if (id == 0u) {
          content.material = position;
        } else if (id <= content.textures.size()) {
          content.textures[id - 1u].position = position;
        }
      }
      return {};
    });
  }
}

void MaterialPanel::DeleteSelection() {
  const std::vector<u32> nodes = canvas_.SelectedNodes();
  const std::vector<u32> links = canvas_.SelectedLinks();
  Edit("Delete", [&](MaterialContent &content) -> VoidResult {
    for (const u32 slot : links) {
      UnlinkSlot(content, slot);
    }
    // Sorted, so from the back the indices stay right. The material node stays.
    for (size_t i = nodes.size(); i > 0u; --i) {
      if (nodes[i - 1u] > 0u) {
        RemoveTexture(content, nodes[i - 1u] - 1u);
      }
    }
    return {};
  });
  canvas_.ClearSelection();
}

void MaterialPanel::DrawValues(const ThemeTokens &theme) {
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(Px(6.0f), Px(4.0f)));
  FieldHeading(theme, scale_, "Material");
  gfx_3d::MaterialAsset values = document_.Content().asset;
  Reflect<gfx_3d::MaterialAsset>::ForEachField(values, [&](const char *name, auto &value,
                                                           const FieldMeta &meta) {
    using T = std::remove_cvref_t<decltype(value)>;
    // The files are the graph's business, and the version the engine's.
    if constexpr (!std::is_same_v<T, std::string> && !std::is_same_v<T, u32>) {
      const std::string label = LabelOf(name, meta);
      FieldLabel(label.c_str());
      ImGui::PushID(name);
      const u64 key = (static_cast<u64>(ImGui::GetID("value")) << 1u) | 1u;
      bool changed = false;
      if constexpr (std::is_same_v<T, bool>) {
        changed = ImGui::Checkbox("##value", &value);
      } else if constexpr (std::is_same_v<T, f32>) {
        const f32 min = std::isfinite(meta.min) ? static_cast<f32>(meta.min) : -FLT_MAX;
        const f32 max = std::isfinite(meta.max) ? static_cast<f32>(meta.max) : FLT_MAX;
        changed = ImGui::DragFloat("##value", &value, std::isfinite(meta.max) ? 0.005f : 0.02f, min,
                                   max, "%.2f", ImGuiSliderFlags_AlwaysClamp) &&
                  std::isfinite(value);
      } else if constexpr (std::is_same_v<T, glm::vec3>) {
        if (meta.hint == FieldHint::Color) {
          glm::vec3 srgb = glm::convertLinearToSRGB(value);
          const bool hdr = std::string_view(name).contains("emissive") || !std::isfinite(meta.max);
          const ImGuiColorEditFlags flags =
              ImGuiColorEditFlags_Float | ImGuiColorEditFlags_NoInputs |
              (hdr ? ImGuiColorEditFlags_HDR : ImGuiColorEditFlags_None);
          if (ImGui::ColorEdit3("##value", &srgb.x, flags)) {
            value = glm::convertSRGBToLinear(srgb);
            changed = true;
          }
        } else {
          changed = ImGui::DragFloat3("##value", &value.x, 0.02f);
        }
      } else if constexpr (std::is_same_v<T, glm::vec4>) {
        if (meta.hint == FieldHint::Color) {
          glm::vec4 srgb(glm::convertLinearToSRGB(glm::vec3(value)), value.a);
          const bool hdr = std::string_view(name).contains("emissive") || !std::isfinite(meta.max);
          const ImGuiColorEditFlags flags =
              ImGuiColorEditFlags_Float | ImGuiColorEditFlags_NoInputs |
              (hdr ? ImGuiColorEditFlags_HDR : ImGuiColorEditFlags_None);
          if (ImGui::ColorEdit4("##value", &srgb.x, flags)) {
            value = glm::vec4(glm::convertSRGBToLinear(glm::vec3(srgb)), srgb.a);
            changed = true;
          }
        } else {
          changed = ImGui::DragFloat4("##value", &value.x, 0.02f);
        }
      } else if constexpr (std::is_same_v<T, gfx::MaterialBlendMode>) {
        int index = static_cast<int>(value);
        changed = ImGui::Combo("##value", &index, kBlendNames.data(),
                               static_cast<int>(kBlendNames.size()));
        value = static_cast<T>(index);
      }
      const bool ended = ImGui::IsItemDeactivated();
      ImGui::PopID();
      if (changed) {
        Edit(("Set " + label).c_str(),
             [&](MaterialContent &content) -> VoidResult {
               content.asset = values;
               return {};
             },
             key);
      }
      if (ended) {
        document_.History().Seal();
      }
    }
  });
  ImGui::PopStyleVar();
}

} // namespace mosaic::editor
