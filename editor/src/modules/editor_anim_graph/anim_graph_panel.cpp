#include "modules/editor_anim_graph/anim_graph_panel.hpp"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <format>
#include <utility>

#include <IconsLucide.h>

#include <mosaic/app/app.hpp>

#include "modules/editor_core/asset_drag.hpp"
#include "modules/editor_core/asset_list.hpp"
#include "modules/editor_core/fuzzy_match.hpp"
#include "modules/editor_core/notifications.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/selection.hpp"
#include "modules/editor_core/unsaved_changes.hpp"
#include "modules/editor_anim_graph/graph_layout.hpp"
#include "node_graph/graph_widgets.hpp"
#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/search_field.hpp"
#include "modules/editor_theme/theme_service.hpp"
#include "modules/editor_theme/text.hpp"

namespace mosaic::editor {

using animation::AnimGraphAsset;
using animation::GraphNode;
using animation::NodeKind;
using animation::TransitionDesc;

namespace {

constexpr const char *kDocument = "anim_graph";
constexpr const char *kAddPopup = "##add";
constexpr const char *kJumpPopup = "##jump";
constexpr const char *kFilePopup = "##files";
constexpr const char *kExtension = ".animgraph";
constexpr f32 kFieldsWidth = 280.0f;
constexpr f32 kPasteOffset = 24.0f;

[[nodiscard]] std::string FileName(std::string_view path) {
  std::string_view name = path.substr(path.rfind('/') + 1u);
  if (name.ends_with(kExtension)) {
    name.remove_suffix(std::string_view(kExtension).size());
  }
  return std::string(name);
}

// The muted line of a node without inputs.
[[nodiscard]] std::string_view Detail(const GraphNode &node) noexcept {
  switch (node.kind) {
  case NodeKind::ClipSampler:
    return node.clip.empty() ? "No clip" : std::string_view(node.clip);
  case NodeKind::BlendSpace1D:
    return node.x_var.empty() ? "No axis" : std::string_view(node.x_var);
  case NodeKind::BlendSpace2D:
    return node.x_var.empty() || node.y_var.empty() ? "No axes" : std::string_view(node.x_var);
  case NodeKind::StateMachine:
    return "No states";
  default:
    return {};
  }
}

[[nodiscard]] std::string Describe(const GraphNode &machine, const TransitionDesc &transition) {
  const auto name = [&](u32 state) {
    return state < machine.states.size() ? machine.states[state].name : std::string("Any state");
  };
  std::string text = std::format("{} to {}, {:.2f} s", name(transition.from), name(transition.to),
                                 transition.duration);
  for (const animation::Condition &condition : transition.conditions) {
    text += '\n';
    text += condition.var.empty() ? "No variable" : condition.var;
    using animation::Compare;
    switch (condition.op) {
    case Compare::Greater:
      text += std::format(" > {:g}", condition.value);
      break;
    case Compare::Less:
      text += std::format(" < {:g}", condition.value);
      break;
    case Compare::GreaterEqual:
      text += std::format(" >= {:g}", condition.value);
      break;
    case Compare::LessEqual:
      text += std::format(" <= {:g}", condition.value);
      break;
    case Compare::Equal:
      text += std::format(" = {:g}", condition.value);
      break;
    case Compare::NotEqual:
      text += std::format(" is not {:g}", condition.value);
      break;
    case Compare::IsTrue:
      text += " is true";
      break;
    case Compare::IsFalse:
      text += " is false";
      break;
    case Compare::TriggerSet:
      text += " is set";
      break;
    }
  }
  if (transition.exit_time > 0.0f) {
    text += std::format("\nnot before {:.0f}% of the clip", transition.exit_time * 100.0f);
  }
  return text;
}

} // namespace

AnimGraphPanel::AnimGraphPanel(App &app)
    : app_(app), fields_(document_, canvas_, [this](const VoidResult &result) { Report(result); }) {
  const auto on_canvas = [this](App &) { return document_.IsOpen() && canvas_.IsFocused(); };
  const auto has_selection = [this](App &) {
    return document_.IsOpen() && canvas_.IsFocused() &&
           (!canvas_.SelectedNodes().empty() || !canvas_.SelectedLinks().empty());
  };
  const auto plain = [this](void (AnimGraphPanel::*action)()) {
    return [this, action](App &) -> VoidResult {
      (this->*action)();
      return {};
    };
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
      {.id = "edit.copy", .enabled = has_selection, .run = plain(&AnimGraphPanel::CopySelection)},
      {.id = "edit.cut",
       .enabled = has_selection,
       .run = [this](App &) -> VoidResult {
         CopySelection();
         DeleteSelection();
         return {};
       }},
      {.id = "edit.paste",
       .enabled =
           [this](App &) { return document_.IsOpen() && canvas_.IsFocused() && !clip_.IsEmpty(); },
       .run = [this](App &) -> VoidResult {
         glm::vec2 first(FLT_MAX);
         const auto include = [&](glm::vec2 position) { first = glm::min(first, position); };
         for (const NodePlace &place : clip_.content.places.nodes) {
           if (clip_.is_states) {
             std::ranges::for_each(place.states, include);
           } else {
             include(place.position);
           }
         }
         PasteAt(glm::round(canvas_.PointerPosition() - first));
         return {};
       }},
      {.id = "edit.delete",
       .enabled = has_selection,
       .run = plain(&AnimGraphPanel::DeleteSelection)},
      {.id = "edit.duplicate", .enabled = has_selection, .run = plain(&AnimGraphPanel::Duplicate)},
      {.id = "edit.select_all", .enabled = on_canvas, .run = plain(&AnimGraphPanel::SelectAll)},
      {.id = "viewport.focus", .enabled = on_canvas, .run = [this](App &) -> VoidResult {
         canvas_.Frame();
         return {};
       }}};
}

void AnimGraphPanel::Report(const VoidResult &result) const {
  if (result) {
    return;
  }
  if (auto *notices = app_.Query<Notifications>()) {
    notices->Post("anim_graph", NoticeLevel::Error, "The graph was not changed",
                  result.error().message);
  }
}

ecs::AnimationGraphComponent *AnimGraphPanel::Selected() const {
  const EditId id = app_.Query<SelectionService>()->Primary();
  ecs::World &world = app_.Query<SceneDocument>()->World();
  const ecs::Entity entity = app_.Query<EntityDirectory>()->Resolve(id);
  return world.IsValid(entity) ? world.TryGet<ecs::AnimationGraphComponent>(entity) : nullptr;
}

void AnimGraphPanel::ReloadEntities(std::string_view path) {
  ecs::World &world = app_.Query<SceneDocument>()->World();
  for (const ecs::Entity entity : world.Entities()) {
    auto *graph = world.TryGet<ecs::AnimationGraphComponent>(entity);
    if (graph != nullptr && graph->graph_path.Path() == path) {
      graph->loaded = false;
    }
  }
}

VoidResult AnimGraphPanel::Save() {
  MOSAIC_TRY(document_.Save(*app_.Query<ProjectManager>()));
  ReloadEntities(document_.Path());
  // The edited world is out of reach while its copy plays.
  if (app_.Query<SceneDocument>()->Play() != PlayMode::Editing) {
    reload_after_play_.push_back(document_.Path());
  }
  return {};
}

void AnimGraphPanel::Open(std::string path) {
  app_.Query<UnsavedChanges>()->Guard({kDocument}, [this, path = std::move(path)] {
    const VoidResult opened = document_.Open(*app_.Query<ProjectManager>(), path);
    if (opened) {
      return;
    }
    if (auto *notices = app_.Query<Notifications>()) {
      notices->Post("anim_graph", NoticeLevel::Error, "The graph cannot be opened",
                    opened.error().message);
    }
  });
}

void AnimGraphPanel::ReadAgain(const std::string &path) {
  const VoidResult opened = document_.Open(*app_.Query<ProjectManager>(), path);
  if (auto *notices = app_.Query<Notifications>(); notices != nullptr && !opened) {
    notices->Post("anim_graph", NoticeLevel::Error, "The graph cannot be read again",
                  opened.error().message);
  }
}

// Takes over what another program writes, as long as nothing here would be lost.
void AnimGraphPanel::FollowFile() {
  const auto *list = app_.Query<AssetList>();
  if (list == nullptr || std::exchange(change_count_, list->change_count) == list->change_count) {
    return;
  }
  if (document_.IsOpen() && !document_.IsDirty() && list->HasChanged(document_.Path()) &&
      document_.IsOutdated(*app_.Query<ProjectManager>())) {
    ReadAgain(std::string(document_.Path()));
  }
}

VoidResult AnimGraphPanel::RestoreCopy(const std::string &file, const std::string &path) {
  return document_.RestoreCopy(*app_.Query<ProjectManager>(), file, path);
}

void AnimGraphPanel::Moved(const AssetMove &move) {
  const std::string path = MovedPath(document_.Path(), move.from, move.to);
  if (document_.IsOpen() && (path != document_.Path() || document_.IsDirty())) {
    ReadAgain(path);
  }
}

void AnimGraphPanel::Update() {
  const std::string &root = app_.Query<ProjectManager>()->Root();
  if (root != root_) {
    // The user was asked about changes before the project was closed.
    document_.Close();
    clip_ = {};
    root_ = root;
  }
  FollowFile();
  if (!reload_after_play_.empty() && app_.Query<SceneDocument>()->Play() == PlayMode::Editing) {
    for (const std::string &path : std::exchange(reload_after_play_, {})) {
      ReloadEntities(path);
    }
  }
  if (!std::exchange(drawn_, false)) {
    focused_ = false;
  }
  auto &commands = *app_.Query<CommandRegistry>();
  if (focused_ && document_.IsOpen()) {
    commands.SetFocused(this, focused_commands_);
  } else {
    commands.ClearFocused(this);
  }
}

void AnimGraphPanel::FindLive() {
  live_.reset();
  running_ = nullptr;
  clips_.clear();
  joints_ = {};
  const EditId id = app_.Query<SelectionService>()->Primary();
  ecs::World &world = app_.Query<SceneDocument>()->World();
  const ecs::Entity entity = app_.Query<EntityDirectory>()->Resolve(id);
  if (!world.IsValid(entity)) {
    return;
  }
  if (const auto *animator = world.TryGetConst<ecs::AnimatorComponent>(entity)) {
    for (const assets::AnimationClip &clip : animator->clips) {
      clips_.push_back(clip.name);
    }
  }
  if (const auto *skeleton = world.TryGetConst<ecs::SkeletonComponent>(entity)) {
    joints_ = skeleton->skeleton.joint_names;
  }
  auto *graph = world.TryGet<ecs::AnimationGraphComponent>(entity);
  if (graph == nullptr || graph->graph_path.Path() != document_.Path()) {
    return;
  }
  running_ = graph;
  if (graph->def == nullptr) {
    return;
  }
  if (compiled_of_ != document_.AssetRevision()) {
    compiled_ = CompiledNodes(document_.Asset());
    compiled_of_ = document_.AssetRevision();
    matched_.reset();
  }
  if (matched_ != graph->def) {
    matched_ = graph->def;
    matches_ = compiled_.Match(document_.Asset(), *graph->def);
  }
  if (matches_) {
    live_ = ReadLive(compiled_, document_.Asset(), document_.Level(), graph->context);
  }
}

void AnimGraphPanel::Draw() {
  drawn_ = true;
  scale_ = ImGui::GetStyle().FontScaleMain;
  const bool in_front = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
  focused_ = in_front || (focused_ && ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId |
                                                                 ImGuiPopupFlags_AnyPopupLevel));
  if (!app_.Query<ProjectManager>()->IsOpen()) {
    EmptyState(app_.Query<ThemeService>()->Current(), ICON_LC_WORKFLOW, "No project is open",
               "Animation graphs belong to a project.");
    return;
  }
  // Whatever comes with one press of the mouse is one step, and nothing after it.
  if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    document_.History().Seal();
  }
  if (!document_.IsOpen()) {
    DrawNothingOpen();
    AcceptDrop();
    return;
  }

  DrawFileBar();
  FindLive();
  const ImVec2 room = ImGui::GetContentRegionAvail();
  const f32 status = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y;
  const f32 height = std::max(room.y - status, 1.0f);
  const f32 fields = std::min(Px(kFieldsWidth), std::floor(room.x * 0.45f));

  if (shown_layout_ != document_.LayoutRevision()) {
    canvas_.Reset();
    shown_layout_ = document_.LayoutRevision();
  }
  if (shown_path_ != document_.Path() || shown_level_ != document_.Level()) {
    shown_path_ = document_.Path();
    shown_level_ = document_.Level();
    canvas_.FrameAtOnce();
  }
  const ThemeTokens &theme = app_.Query<ThemeService>()->Current();
  if (ImGui::BeginChild("canvas", {room.x - fields - ImGui::GetStyle().ItemSpacing.x, height},
                        ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground)) {
    canvas_.Begin(theme, scale_);
    if (document_.Level().IsMachine()) {
      DrawStates();
    } else {
      DrawNodes();
    }
    const GraphCanvas::Events events = canvas_.End();
    AcceptDrop();
    HandleEvents(events);
    HandleKeys();
    DrawAddList();
    DrawJumpPopup();
  }
  ImGui::EndChild();
  ImGui::SameLine();
  if (ImGui::BeginChild("fields", {0.0f, height}, ImGuiChildFlags_None,
                        ImGuiWindowFlags_NoBackground)) {
    fields_.Draw({.theme = theme,
                  .scale = scale_,
                  .clips = clips_,
                  .joints = joints_,
                  .context = live_ ? &running_->context : nullptr});
  }
  ImGui::EndChild();
  DrawStatusLine();
}

void AnimGraphPanel::AcceptDrop() {
  if (!ImGui::BeginDragDropTarget()) {
    return;
  }
  const ImGuiPayload *const peeked = ImGui::GetDragDropPayload();
  if (peeked != nullptr && peeked->IsDataType(kAssetPayload)) {
    const std::string_view path = static_cast<const char *>(peeked->Data);
    if (!path.ends_with(kExtension)) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_NotAllowed);
    } else if (ImGui::AcceptDragDropPayload(kAssetPayload) != nullptr) {
      Open(std::string(path));
    }
  }
  ImGui::EndDragDropTarget();
}

void AnimGraphPanel::DrawFileList() {
  const auto &project = *app_.Query<ProjectManager>();
  const ecs::AnimationGraphComponent *const selected = Selected();
  const std::string of_selected = selected != nullptr ? selected->graph_path.Path() : "";
  if (!of_selected.empty() && of_selected != document_.Path()) {
    if (ImGui::Selectable(
            std::format(ICON_LC_BOX "  {} of the selected entity", FileName(of_selected))
                .c_str())) {
      Open(of_selected);
    }
    ImGui::Separator();
  }

  std::shared_ptr<const std::vector<std::string>> paths;
  if (const auto *kept = app_.Query<AssetList>()) {
    paths = kept->paths;
  }
  if (!paths) {
    if (auto files = project.Files()) {
      paths = std::make_shared<const std::vector<std::string>>(std::move(*files));
    }
  }
  bool any = false;
  if (paths) {
    for (const std::string &path : *paths) {
      if (!path.ends_with(kExtension)) {
        continue;
      }
      any = true;
      if (ImGui::Selectable(path.c_str(), path == document_.Path()) && path != document_.Path()) {
        Open(path);
      }
    }
  }
  if (!any) {
    ImGui::TextDisabled("The project has no animation graphs yet.");
  }
  const std::string anim_hint =
      project.Config().AssetDirectory(AssetKind::AnimGraph) + "/name.animgraph";
  ImGui::Separator();
  ImGui::SetNextItemWidth(Px(260.0f));
  const bool entered =
      ImGui::InputTextWithHint("##new", anim_hint.c_str(), new_path_.data(), new_path_.size(),
                               ImGuiInputTextFlags_EnterReturnsTrue);
  ImGui::SameLine();
  ImGui::BeginDisabled(new_path_[0] == '\0');
  const bool pressed = ImGui::Button(ICON_LC_PLUS "  New graph");
  ImGui::EndDisabled();
  if ((entered || pressed) && new_path_[0] != '\0') {
    std::string path =
        project.Config().ResolveAssetPath(AssetKind::AnimGraph, new_path_.data(), kExtension);
    new_path_ = {};
    ImGui::CloseCurrentPopup();
    app_.Query<UnsavedChanges>()->Guard({kDocument}, [this, path] {
      const VoidResult created = document_.Create(*app_.Query<ProjectManager>(), path);
      if (created) {
        return;
      }
      if (auto *notices = app_.Query<Notifications>()) {
        notices->Post("anim_graph", NoticeLevel::Error, "The graph cannot be created",
                      created.error().message);
      }
    });
  }
}

void AnimGraphPanel::DrawNothingOpen() {
  const f32 width = std::min(Px(420.0f), ImGui::GetContentRegionAvail().x);
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                       std::floor((ImGui::GetContentRegionAvail().x - width) * 0.5f));
  if (ImGui::BeginChild("files", {width, 0.0f}, ImGuiChildFlags_None,
                        ImGuiWindowFlags_NoBackground)) {
    EmptyState(app_.Query<ThemeService>()->Current(), ICON_LC_WORKFLOW, "No graph is open",
               "Choose one below, drop one here, or make a new one.");
    ImGui::Dummy({0.0f, Px(4.0f)});
    DrawFileList();
  }
  ImGui::EndChild();
}

void AnimGraphPanel::DrawFileBar() {
  const std::string label = FileName(document_.Path()) + "  " ICON_LC_CHEVRON_DOWN "###file";
  if (QuietButton(label.c_str(), document_.Path().c_str())) {
    ImGui::OpenPopup(kFilePopup);
  }
  if (ImGui::BeginPopup(kFilePopup)) {
    DrawFileList();
    ImGui::EndPopup();
  }
  if (document_.IsOpen()) {
    DrawPath();
  }
  ImGui::SameLine();
  const char *const save = ICON_LC_SAVE "  Save";
  const f32 width = ImGui::CalcTextSize(save).x + 2.0f * ImGui::GetStyle().FramePadding.x;
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                       std::max(ImGui::GetContentRegionAvail().x - width, 0.0f));
  ImGui::BeginDisabled(!document_.IsDirty());
  if (QuietButton(save)) {
    if (const VoidResult saved = Save(); !saved) {
      if (auto *notices = app_.Query<Notifications>()) {
        notices->Post("anim_graph", NoticeLevel::Error, "The graph was not saved",
                      saved.error().message);
      }
    }
  }
  ImGui::EndDisabled();
}

void AnimGraphPanel::DrawPath() {
  // Each level but the last leads back to itself.
  const GraphPath level = document_.Level();
  for (size_t depth = 0u; depth <= level.steps.size(); ++depth) {
    GraphPath up;
    up.steps.assign(level.steps.begin(), level.steps.begin() + static_cast<std::ptrdiff_t>(depth));
    std::string name = "Graph";
    if (depth > 0u) {
      GraphPath parent = up;
      parent.steps.pop_back();
      if (up.IsMachine()) {
        name = NodeTitle(FindGraph(document_.Asset(), parent)->nodes[up.steps.back()]);
      } else {
        const GraphNode &machine = *FindMachine(document_.Asset(), parent);
        const auto state = std::ranges::find(machine.states, up.steps.back(),
                                             &animation::StateDesc::sub_graph_index);
        name = state != machine.states.end() ? state->name : "State";
      }
    }
    ImGui::SameLine(0.0f, Px(2.0f));
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled(ICON_LC_CHEVRON_RIGHT);
    ImGui::SameLine(0.0f, Px(2.0f));
    if (depth == level.steps.size()) {
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(name.c_str());
    } else if (QuietButton((name + "###level" + std::to_string(depth)).c_str())) {
      document_.SetLevel(up);
    }
  }
}

void AnimGraphPanel::DrawNodes() {
  const GraphPath &level = document_.Level();
  const AnimGraphAsset &graph = *FindGraph(document_.Asset(), level);
  const GraphPlaces &places = *FindPlaces(document_.Places(), level);
  const std::vector<GraphProblem> &problems = document_.Problems();
  const LiveLevel *const live = Live();
  const auto is_live = [&](u32 id) {
    return live != nullptr && id < live->active.size() && live->active[id] != 0u;
  };

  std::vector<std::string> names;
  std::vector<GraphCanvas::Input> inputs;
  for (u32 id = 0u; id < graph.nodes.size(); ++id) {
    const GraphNode &node = graph.nodes[id];
    const u32 count = std::min(InputCount(node), GraphCanvas::kMaxInputs);
    names.clear();
    inputs.clear();
    for (u32 slot = 0u; slot < count; ++slot) {
      names.push_back(InputName(node, slot));
    }
    for (u32 slot = 0u; slot < count; ++slot) {
      inputs.push_back({names[slot], InputOf(node, slot) != kNoNode});
    }
    GraphCanvas::Mark mark = GraphCanvas::Mark::None;
    std::string message;
    for (const GraphProblem &problem : problems) {
      if (problem.node == id && problem.level == level) {
        mark = std::max(mark, problem.severity == animation::IssueSeverity::Error
                                  ? GraphCanvas::Mark::Error
                                  : GraphCanvas::Mark::Warning);
        message += message.empty() ? problem.message : "\n" + problem.message;
      }
    }
    const ThemeTokens::Colors &tc = app_.Query<ThemeService>()->Current().colors;
    std::optional<glm::vec4> strip;
    switch (node.kind) {
    case NodeKind::Result:
      strip = tc.accent;
      break;
    case NodeKind::ClipSampler:
    case NodeKind::BlendSpace1D:
    case NodeKind::BlendSpace2D:
      strip = tc.success;
      break;
    case NodeKind::StateMachine:
      strip = tc.warning;
      break;
    default:
      strip = tc.accent_hover;
      break;
    }
    canvas_.Add(GraphCanvas::Node{.id = id,
                                  .position = places.nodes[id].position,
                                  .size = NodeExtent(node),
                                  .title = NodeTitle(node),
                                  .icon = KindInfo(node.kind).icon,
                                  .detail = Detail(node),
                                  .inputs = inputs,
                                  .has_output = node.kind != NodeKind::Result,
                                  .is_live = is_live(id),
                                  .mark = mark,
                                  .message = message,
                                  .accent = strip});
  }
  // A link is named by the input it leads to.
  for (u32 id = 0u; id < graph.nodes.size(); ++id) {
    const u32 count = std::min(InputCount(graph.nodes[id]), GraphCanvas::kMaxInputs);
    for (u32 slot = 0u; slot < count; ++slot) {
      if (const u32 source = InputOf(graph.nodes[id], slot); source < graph.nodes.size()) {
        canvas_.Add(GraphCanvas::Link{.id = (id << 10u) | slot,
                                      .source = source,
                                      .target = id,
                                      .input = slot,
                                      .is_live = is_live(source) && is_live(id)});
      }
    }
  }
}

void AnimGraphPanel::DrawStates() {
  const GraphPath &level = document_.Level();
  const GraphNode &machine = *FindMachine(document_.Asset(), level);
  GraphPath around = level;
  around.steps.pop_back();
  const NodePlace &place = FindPlaces(document_.Places(), around)->nodes[level.steps.back()];
  const LiveLevel *const live = Live();
  const glm::vec2 size(NodeMetrics::kStateWidth, NodeMetrics::kStateHeight);

  canvas_.Add(GraphCanvas::Node{.id = GraphCanvas::kExtraNode,
                                .position = place.any_state,
                                .size = size,
                                .title = "Any state",
                                .icon = ICON_LC_ASTERISK,
                                .is_state = true});
  for (u32 id = 0u; id < machine.states.size(); ++id) {
    const animation::StateDesc &state = machine.states[id];
    const bool has_pose = state.sub_graph_index != U32_MAX || InputOf(machine, id) != kNoNode;
    const bool is_current = live != nullptr && live->state == id;
    canvas_.Add(GraphCanvas::Node{
        .id = id,
        .position = place.states[id],
        .size = size,
        .title = state.name.empty() ? std::string_view("State") : std::string_view(state.name),
        .icon = id == machine.default_state        ? ICON_LC_CIRCLE_PLAY
                : state.sub_graph_index != U32_MAX ? ICON_LC_WORKFLOW
                                                   : ICON_LC_CIRCLE,
        .is_state = true,
        .is_live = is_current,
        .progress = is_current && live->previous != kNoNode ? live->progress : 0.0f,
        .mark = has_pose ? GraphCanvas::Mark::None : GraphCanvas::Mark::Error,
        .message = has_pose ? std::string_view{} : std::string_view("The state has no pose")});
  }
  for (u32 i = 0u; i < machine.transitions.size(); ++i) {
    const TransitionDesc &transition = machine.transitions[i];
    const bool any = transition.from == TransitionDesc::kAnyState;
    if (transition.to < machine.states.size() && (any || transition.from < machine.states.size())) {
      canvas_.Add(GraphCanvas::Link{.id = i,
                                    .source = any ? GraphCanvas::kExtraNode : transition.from,
                                    .target = transition.to,
                                    .is_quiet = true,
                                    .is_live = live != nullptr && live->transition == i});
    }
  }
}

void AnimGraphPanel::HandleEvents(const GraphCanvas::Events &events) {
  const GraphPath level = document_.Level();
  const bool states = level.IsMachine();
  // Pulling a link off and dropping it elsewhere is one step.
  constexpr u64 kRelink = 0x2u;
  if (events.detached && !states) {
    const u32 node = *events.detached >> 10u;
    const u32 slot = *events.detached & 1023u;
    Report(document_.Edit(
        "Disconnect",
        [&](GraphContent &content) -> VoidResult {
          Disconnect(content, level, node, slot);
          return {};
        },
        kRelink));
  }
  if (events.connected) {
    const auto &[from, to] = *events.connected;
    if (states) {
      const u32 source =
          from.node == GraphCanvas::kExtraNode ? TransitionDesc::kAnyState : from.node;
      if (source != to.node) {
        Report(document_.Edit("Add Transition", [&](GraphContent &content) -> VoidResult {
          (void)AddTransition(content, level, source, to.node);
          return {};
        }));
      }
    } else {
      Report(document_.Edit(
          "Connect",
          [&](GraphContent &content) {
            return Connect(content, level, from.node, to.node, to.input);
          },
          kRelink));
    }
  } else if (events.dropped) {
    if (states) {
      AddStateAt(canvas_.PointerPosition(), events.dropped);
    } else {
      OpenAddList(canvas_.PointerPosition(), events.dropped);
    }
  }
  if (!events.moved.empty()) {
    document_.Move(states ? "Move States" : "Move Nodes", [&](GraphPlaces &places) {
      if (!states) {
        GraphPlaces &shown = *FindPlaces(places, level);
        for (const auto &[id, position] : events.moved) {
          shown.nodes[id].position = position;
        }
        return;
      }
      GraphPath around = level;
      around.steps.pop_back();
      NodePlace &place = FindPlaces(places, around)->nodes[level.steps.back()];
      for (const auto &[id, position] : events.moved) {
        (id == GraphCanvas::kExtraNode ? place.any_state : place.states[id]) = position;
      }
    });
  }
  if (events.menu) {
    OpenAddList(*events.menu, std::nullopt);
  }
  if (events.hovered_link && states && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    const GraphNode &machine = *FindMachine(document_.Asset(), level);
    if (*events.hovered_link < machine.transitions.size()) {
      ImGui::SetTooltip("%s", Describe(machine, machine.transitions[*events.hovered_link]).c_str());
    }
  }
  if (!events.cut_links.empty()) {
    Report(document_.Edit(states ? "Cut Transitions" : "Cut Links",
                          [&](GraphContent &content) -> VoidResult {
                            if (states) {
                              RemoveTransitions(content, level, events.cut_links);
                            } else {
                              for (const u32 link_id : events.cut_links) {
                                Disconnect(content, level, link_id >> 10u, link_id & 1023u);
                              }
                            }
                            return {};
                          }));
  }
  if (events.delete_requested) {
    DeleteSelection();
  }
  if (events.duplicate_requested) {
    Duplicate();
  }
  if (events.opened) {
    if (states) {
      const GraphNode &machine = *FindMachine(document_.Asset(), level);
      if (*events.opened < machine.states.size() &&
          machine.states[*events.opened].sub_graph_index != U32_MAX) {
        document_.SetLevel(level.Into(machine.states[*events.opened].sub_graph_index));
      }
    } else if (FindGraph(document_.Asset(), level)->nodes[*events.opened].kind ==
               NodeKind::StateMachine) {
      document_.SetLevel(level.Into(*events.opened));
    }
  }
}

void AnimGraphPanel::HandleKeys() {
  if (!canvas_.IsFocused() || ImGui::GetIO().WantTextInput) {
    return;
  }
  const ImGuiIO &io = ImGui::GetIO();
  if (ImGui::IsKeyPressed(ImGuiKey_Tab, false) ||
      (io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_A, false))) {
    OpenAddList(canvas_.PointerPosition(), std::nullopt);
  }
  if ((io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false)) ||
      ImGui::IsKeyPressed(ImGuiKey_Slash, false)) {
    jump_ = {.open = true};
  }
  if (ImGui::IsKeyPressed(ImGuiKey_U, false) && !document_.Level().steps.empty()) {
    GraphPath up = document_.Level();
    up.steps.pop_back();
    document_.SetLevel(up);
  }
  if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) && canvas_.SelectedNodes().size() == 1u) {
    const u32 sel = canvas_.SelectedNodes().front();
    const GraphPath level = document_.Level();
    if (level.IsMachine()) {
      const GraphNode &machine = *FindMachine(document_.Asset(), level);
      if (sel < machine.states.size() && machine.states[sel].sub_graph_index != U32_MAX) {
        document_.SetLevel(level.Into(machine.states[sel].sub_graph_index));
      }
    } else if (FindGraph(document_.Asset(), level)->nodes[sel].kind == NodeKind::StateMachine) {
      document_.SetLevel(level.Into(sel));
    }
  }
  // Ctrl+C / Ctrl+X / Ctrl+V are routed through CommandRegistry focused commands when focused.
}

void AnimGraphPanel::DrawJumpPopup() {
  if (std::exchange(jump_.open, false)) {
    ImGui::OpenPopup(kJumpPopup);
  }
  ImGui::SetNextWindowSize({Px(260.0f), 0.0f});
  if (!ImGui::BeginPopup(kJumpPopup)) {
    return;
  }
  if (ImGui::IsWindowAppearing()) {
    ImGui::SetKeyboardFocusHere();
  }
  ImGui::SetNextItemWidth(-FLT_MIN);
  if (SearchField("##jump_query", "Jump to node...", jump_.query)) {
    jump_.picked = 0u;
  }
  const GraphPath &level = document_.Level();
  std::vector<u32> ids;
  std::vector<std::string> labels;
  if (level.IsMachine()) {
    const GraphNode &machine = *FindMachine(document_.Asset(), level);
    for (u32 i = 0u; i < machine.states.size(); ++i) {
      ids.push_back(i);
      labels.push_back(machine.states[i].name.empty() ? std::format("State #{}", i)
                                                      : machine.states[i].name);
    }
  } else {
    const AnimGraphAsset &graph = *FindGraph(document_.Asset(), level);
    for (u32 i = 0u; i < graph.nodes.size(); ++i) {
      ids.push_back(i);
      labels.push_back(std::string(NodeTitle(graph.nodes[i])));
    }
  }
  std::vector<std::string_view> views;
  views.reserve(labels.size());
  for (const std::string &s : labels) {
    views.push_back(s);
  }
  std::vector<u32> order;
  RankByQuery(jump_.query.data(), views, order);
  const u32 count = static_cast<u32>(order.size());
  if (count > 0u) {
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) {
      jump_.picked = (jump_.picked + 1u) % count;
    } else if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) {
      jump_.picked = (jump_.picked + count - 1u) % count;
    }
  } else {
    ImGui::TextDisabled("No matching node");
  }
  std::optional<u32> chosen;
  for (u32 i = 0u; i < count; ++i) {
    const u32 idx = order[i];
    if (ImGui::Selectable(std::format("{}###jump_{}", labels[idx], ids[idx]).c_str(),
                          i == jump_.picked)) {
      chosen = ids[idx];
    }
  }
  if (count > 0u && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
                     ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false))) {
    chosen = ids[order[std::min(jump_.picked, count - 1u)]];
  }
  if (chosen) {
    canvas_.FocusNode(*chosen);
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

void AnimGraphPanel::OpenAddList(glm::vec2 position, std::optional<GraphCanvas::Pin> from) {
  add_ = {.open = true, .position = glm::round(position), .from = from};
}

void AnimGraphPanel::DrawAddList() {
  if (std::exchange(add_.open, false)) {
    ImGui::OpenPopup(kAddPopup);
  }
  ImGui::SetNextWindowSize({Px(240.0f), 0.0f});
  if (!ImGui::BeginPopup(kAddPopup)) {
    return;
  }
  if (document_.Level().IsMachine()) {
    if (ImGui::IsWindowAppearing()) {
      ImGui::SetKeyboardFocusHere();
    }
    if (ImGui::Selectable(ICON_LC_PLUS "  State")) {
      AddStateAt(add_.position, std::nullopt);
    }
    ImGui::EndPopup();
    return;
  }

  if (ImGui::IsWindowAppearing()) {
    ImGui::SetKeyboardFocusHere();
  }
  ImGui::SetNextItemWidth(-FLT_MIN);
  if (SearchField("##query", "Add a node", add_.query)) {
    add_.picked = 0u;
  }
  std::vector<NodeKind> kinds;
  std::vector<std::string_view> names;
  for (const NodeKind kind : AddableKinds()) {
    // A link that comes out of a node can only go into one with an input.
    if (add_.from && add_.from->is_output) {
      GraphContent probe = MakeEmptyGraph();
      const u32 id = AddNode(probe, {}, kind, {});
      if (InputCount(probe.asset.nodes[id]) == 0u) {
        continue;
      }
    }
    kinds.push_back(kind);
    names.push_back(KindInfo(kind).name);
  }
  std::vector<u32> order;
  RankByQuery(add_.query.data(), names, order);
  const u32 count = static_cast<u32>(order.size());
  if (count > 0u) {
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) {
      add_.picked = (add_.picked + 1u) % count;
    } else if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) {
      add_.picked = (add_.picked + count - 1u) % count;
    }
  } else {
    ImGui::TextDisabled("No node of that name");
  }
  std::optional<NodeKind> chosen;
  for (u32 i = 0u; i < count; ++i) {
    const NodeKindInfo info = KindInfo(kinds[order[i]]);
    if (ImGui::Selectable(std::format("{}  {}", info.icon, info.name).c_str(), i == add_.picked)) {
      chosen = kinds[order[i]];
    }
  }
  if (count > 0u && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
                     ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false))) {
    chosen = kinds[order[std::min(add_.picked, count - 1u)]];
  }
  if (chosen) {
    AddFromList(*chosen);
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

void AnimGraphPanel::AddFromList(NodeKind kind) {
  const GraphPath level = document_.Level();
  u32 added = kNoNode;
  const VoidResult result = document_.Edit(
      std::format("Add {}", KindInfo(kind).name), [&](GraphContent &content) -> VoidResult {
        glm::vec2 position = add_.position;
        if (add_.from && !add_.from->is_output) {
          position.x -= NodeMetrics::kWidth;
        }
        added = AddNode(content, level, kind, position);
        if (!add_.from) {
          return {};
        }
        return add_.from->is_output
                   ? Connect(content, level, add_.from->node, added, 0u)
                   : Connect(content, level, added, add_.from->node, add_.from->input);
      });
  Report(result);
  if (result) {
    canvas_.Select({added});
  }
}

void AnimGraphPanel::AddStateAt(glm::vec2 position, std::optional<GraphCanvas::Pin> from) {
  const GraphPath level = document_.Level();
  u32 added = kNoNode;
  Report(document_.Edit("Add State", [&](GraphContent &content) -> VoidResult {
    if (from && !from->is_output) {
      position.x -= NodeMetrics::kStateWidth;
    }
    added = AddState(content, level, glm::round(position));
    if (from && from->is_output) {
      (void)AddTransition(
          content, level,
          from->node == GraphCanvas::kExtraNode ? TransitionDesc::kAnyState : from->node, added);
    } else if (from) {
      (void)AddTransition(content, level, added, from->node);
    }
    return {};
  }));
  canvas_.Select({added});
}

void AnimGraphPanel::DeleteSelection() {
  const GraphPath level = document_.Level();
  const std::vector<u32> nodes = canvas_.SelectedNodes();
  const std::vector<u32> links = canvas_.SelectedLinks();
  if (nodes.empty() && links.empty()) {
    return;
  }
  Report(document_.Edit("Delete", [&](GraphContent &content) -> VoidResult {
    // Links first: their numbers hold only until nodes are removed.
    if (level.IsMachine()) {
      RemoveTransitions(content, level, links);
      std::vector<u32> states = nodes;
      std::erase(states, GraphCanvas::kExtraNode);
      RemoveStates(content, level, states);
    } else {
      for (const u32 link : links) {
        Disconnect(content, level, link >> 10u, link & 1023u);
      }
      RemoveNodes(content, level, nodes);
    }
    return {};
  }));
  canvas_.ClearSelection();
}

void AnimGraphPanel::CopySelection() {
  std::vector<u32> nodes = canvas_.SelectedNodes();
  std::erase(nodes, GraphCanvas::kExtraNode);
  GraphClip clip = Copy({document_.Asset(), document_.Places()}, document_.Level(), nodes);
  if (!clip.IsEmpty()) {
    clip_ = std::move(clip);
  }
}

void AnimGraphPanel::PasteAt(glm::vec2 offset) {
  if (clip_.IsEmpty() || clip_.is_states != document_.Level().IsMachine()) {
    return;
  }
  std::vector<u32> added;
  Report(document_.Edit("Paste", [&](GraphContent &content) -> VoidResult {
    added = Paste(content, document_.Level(), clip_, offset);
    return {};
  }));
  canvas_.Select(std::move(added));
}

void AnimGraphPanel::Duplicate() {
  // What was copied before stays on the clipboard.
  GraphClip kept = std::exchange(clip_, {});
  CopySelection();
  PasteAt({kPasteOffset, kPasteOffset});
  clip_ = std::move(kept);
}

void AnimGraphPanel::SelectAll() {
  const GraphPath &level = document_.Level();
  const size_t count = level.IsMachine() ? FindMachine(document_.Asset(), level)->states.size()
                                         : FindGraph(document_.Asset(), level)->nodes.size();
  std::vector<u32> all(count);
  for (u32 id = 0u; id < count; ++id) {
    all[id] = id;
  }
  canvas_.Select(std::move(all));
}

void AnimGraphPanel::ShowProblem(const GraphProblem &problem) {
  document_.SetLevel(problem.level);
  if (problem.node != kNoNode) {
    canvas_.Select({problem.node});
    canvas_.Frame();
  }
}

void AnimGraphPanel::DrawStatusLine() {
  const ThemeTokens::Colors &colors = app_.Query<ThemeService>()->Current().colors;
  const std::vector<GraphProblem> &problems = document_.Problems();
  const f32 left = ImGui::GetCursorPosX();
  if (running_ != nullptr) {
    const char *text = ICON_LC_CIRCLE_PAUSE "  The selected entity does not run it";
    glm::vec4 color = colors.text_muted;
    if (!running_->load_error.empty()) {
      text = ICON_LC_CIRCLE_X "  The selected entity cannot load it";
      color = colors.danger;
    } else if (live_) {
      text = ICON_LC_ACTIVITY "  The selected entity runs it";
      color = colors.success;
    } else if (running_->def != nullptr) {
      text = ICON_LC_HISTORY "  The selected entity runs what was saved before";
    }
    const f32 width = ImGui::CalcTextSize(text).x;
    ImGui::SetCursorPosX(left + std::max(ImGui::GetContentRegionAvail().x - width, 0.0f));
    ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(ImGuiCol_Text, ToImVec4(color));
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
    if (!running_->load_error.empty()) {
      ImGui::SetItemTooltip("%s", running_->load_error.c_str());
    }
    ImGui::SameLine();
    ImGui::SetCursorPosX(left);
  }
  if (problems.empty()) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled(ICON_LC_CHECK "  No problems");
    return;
  }
  const auto worst =
      std::ranges::find(problems, animation::IssueSeverity::Error, &GraphProblem::severity);
  const GraphProblem &first = worst != problems.end() ? *worst : problems.front();
  const std::string line =
      problems.size() == 1u ? std::format(ICON_LC_TRIANGLE_ALERT "  {}###problems", first.message)
                            : std::format(ICON_LC_TRIANGLE_ALERT "  {}, and {} more###problems",
                                          first.message, problems.size() - 1u);
  ImGui::PushStyleColor(ImGuiCol_Text,
                        ToImVec4(worst != problems.end() ? colors.danger : colors.warning));
  if (QuietButton(line.c_str())) {
    ImGui::OpenPopup("##problems");
  }
  ImGui::PopStyleColor();
  if (ImGui::BeginPopup("##problems")) {
    std::optional<GraphProblem> chosen;
    for (size_t i = 0u; i < problems.size(); ++i) {
      const GraphProblem &problem = problems[i];
      const AnimGraphAsset &graph = *FindGraph(document_.Asset(), problem.level);
      const std::string_view where =
          problem.node < graph.nodes.size() ? NodeTitle(graph.nodes[problem.node]) : "Graph";
      if (ImGui::Selectable(std::format("{}: {}##{}", where, problem.message, i).c_str())) {
        chosen = problem;
      }
    }
    ImGui::EndPopup();
    if (chosen) {
      ShowProblem(*chosen);
    }
  }
}

} // namespace mosaic::editor
