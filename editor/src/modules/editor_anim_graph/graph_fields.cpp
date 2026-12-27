#include "modules/editor_anim_graph/graph_fields.hpp"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

#include <IconsLucide.h>
#include <imgui.h>

#include "node_graph/graph_widgets.hpp"
#include "modules/editor_theme/imgui_style.hpp"

namespace mosaic::editor {

using animation::AnimGraphAsset;
using animation::AnimVar;
using animation::BoneMask;
using animation::Compare;
using animation::Condition;
using animation::GraphNode;
using animation::NodeKind;
using animation::TransitionDesc;

namespace {

constexpr f32 kDegrees = 57.29577951f;
constexpr std::array kTypeNames{"Float", "Bool", "Int", "Trigger", "Vector 2", "Vector 3"};
constexpr std::array kModeNames{"Inertialize", "Cross-fade", "Frozen"};
constexpr std::array kCompareNames{"above", "below",   "at least", "at most", "equal to",
                                   "not",   "is true", "is false", "is set"};

[[nodiscard]] const char *NameOf(Compare op) noexcept {
  return kCompareNames[static_cast<size_t>(op)];
}

[[nodiscard]] std::span<const Compare> OperatorsFor(animation::VarType type) noexcept {
  static constexpr std::array kNumbers{Compare::Greater,   Compare::Less,  Compare::GreaterEqual,
                                       Compare::LessEqual, Compare::Equal, Compare::NotEqual};
  static constexpr std::array kBools{Compare::IsTrue, Compare::IsFalse};
  static constexpr std::array kTriggers{Compare::TriggerSet};
  switch (type) {
  case animation::VarType::Bool:
    return kBools;
  case animation::VarType::Trigger:
    return kTriggers;
  default:
    return kNumbers;
  }
}

// Keeps the id apart from 0, which stands for no merging.
[[nodiscard]] u64 LastItemKey() noexcept {
  return (static_cast<u64>(ImGui::GetItemID()) << 1u) | 1u;
}

template <typename T> void EraseAt(std::vector<T> &items, size_t index) {
  items.erase(items.begin() + static_cast<std::ptrdiff_t>(index));
}

} // namespace

GraphFields::GraphFields(GraphDocument &document, GraphCanvas &canvas,
                         std::function<void(const VoidResult &)> report)
    : document_(document), canvas_(canvas), report_(std::move(report)) {}

void GraphFields::Apply(const char *label, const std::function<VoidResult(GraphContent &)> &change,
                        u64 merge_key) {
  report_(document_.Edit(label, change, merge_key));
}

void GraphFields::Commit(const char *label, u32 id, const Node &changed) {
  const u64 key = LastItemKey();
  const GraphPath level = document_.Level();
  Apply(
      label,
      [&](GraphContent &content) -> VoidResult {
        AnimGraphAsset &graph = *FindGraph(content.asset, level);
        graph.nodes[id] = changed;
        std::ranges::move(new_variables_, std::back_inserter(graph.variables));
        std::ranges::move(new_masks_, std::back_inserter(graph.masks));
        return {};
      },
      key);
  if (!new_variables_.empty() || !new_masks_.empty()) {
    document_.History().Seal();
  }
  new_variables_.clear();
  new_masks_.clear();
}

std::vector<AnimVar> GraphFields::VisibleVariables() const {
  // Those of the graphs around a nested one are there when it runs, and win over its own.
  std::vector<AnimVar> variables;
  GraphPath level;
  for (size_t depth = 0u; depth <= document_.Level().steps.size(); depth += 2u) {
    level.steps.assign(document_.Level().steps.begin(),
                       document_.Level().steps.begin() + static_cast<std::ptrdiff_t>(depth));
    for (const AnimVar &variable : FindGraph(document_.Asset(), level)->variables) {
      if (std::ranges::find(variables, variable.name, &AnimVar::name) == variables.end()) {
        variables.push_back(variable);
      }
    }
  }
  return variables;
}

std::vector<BoneMask> GraphFields::VisibleMasks() const {
  std::vector<BoneMask> masks;
  GraphPath level;
  for (size_t depth = 0u; depth <= document_.Level().steps.size(); depth += 2u) {
    level.steps.assign(document_.Level().steps.begin(),
                       document_.Level().steps.begin() + static_cast<std::ptrdiff_t>(depth));
    for (const BoneMask &mask : FindGraph(document_.Asset(), level)->masks) {
      if (std::ranges::find(masks, mask.name, &BoneMask::name) == masks.end()) {
        masks.push_back(mask);
      }
    }
  }
  return masks;
}

void GraphFields::Heading(std::string_view title) {
  FieldHeading(input_->theme, input_->scale, title);
}

bool GraphFields::SmallButton(const char *id, const char *icon, const char *tooltip) {
  const f32 side = ImGui::GetFrameHeight();
  ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
  ImGui::PushStyleVarX(ImGuiStyleVar_FramePadding, 0.0f);
  ImGui::PushID(id);
  const bool pressed = ImGui::Button(icon, {side, side});
  ImGui::PopID();
  ImGui::PopStyleVar();
  ImGui::PopStyleColor();
  ImGui::SetItemTooltip("%s", tooltip);
  return pressed;
}

bool GraphFields::Text(const char *id, std::string &value, const char *hint,
                       std::span<const std::string> offers) {
  std::array<char, 256> buffer{};
  std::memcpy(buffer.data(), value.data(), std::min(value.size(), buffer.size() - 1u));
  const f32 side = ImGui::GetFrameHeight();
  ImGui::PushID(id);
  if (!offers.empty()) {
    ImGui::SetNextItemWidth(std::max(ImGui::GetContentRegionAvail().x - side, side));
  }
  bool changed = ImGui::InputTextWithHint("##text", hint, buffer.data(), buffer.size());
  if (ImGui::IsItemDeactivated()) {
    document_.History().Seal();
  }
  if (changed) {
    value = buffer.data();
  } else if (!offers.empty()) {
    ImGui::SameLine(0.0f, 0.0f);
    if (SmallButton("offers", ICON_LC_CHEVRON_DOWN, "Choose from the selected entity")) {
      ImGui::OpenPopup("##offers");
    }
    if (ImGui::BeginPopup("##offers")) {
      for (const std::string &offer : offers) {
        if (ImGui::Selectable(offer.c_str(), offer == value)) {
          value = offer;
          changed = true;
        }
      }
      ImGui::EndPopup();
    }
  }
  ImGui::PopID();
  return changed;
}

bool GraphFields::Number(const char *id, f32 &value, f32 speed, f32 min, f32 max,
                         const char *format) {
  const bool changed =
      ImGui::DragFloat(id, &value, speed, min, max, format, ImGuiSliderFlags_AlwaysClamp);
  if (ImGui::IsItemDeactivated()) {
    document_.History().Seal();
  }
  return changed && std::isfinite(value);
}

bool GraphFields::Variable(const char *id, std::string &value,
                           std::initializer_list<VarType> types) {
  if (!ImGui::BeginCombo(id, value.empty() ? "None" : value.c_str())) {
    return false;
  }
  bool changed = false;
  if (ImGui::Selectable("None", value.empty())) {
    value.clear();
    changed = true;
  }
  for (const AnimVar &variable : VisibleVariables()) {
    if (std::ranges::find(types, variable.type) != types.end() && !variable.name.empty() &&
        ImGui::Selectable(variable.name.c_str(), variable.name == value)) {
      value = variable.name;
      changed = true;
    }
  }
  ImGui::Separator();
  if (ImGui::Selectable(ICON_LC_PLUS "  New variable")) {
    AnimGraphAsset names;
    names.variables = VisibleVariables();
    AnimVar created{.name = FreeVariableName(names, "variable"), .type = *types.begin()};
    value = created.name;
    new_variables_.push_back(std::move(created));
    changed = true;
  }
  ImGui::EndCombo();
  return changed;
}

bool GraphFields::Mask(const char *id, std::string &value) {
  if (!ImGui::BeginCombo(id, value.empty() ? "Whole body" : value.c_str())) {
    return false;
  }
  bool changed = false;
  if (ImGui::Selectable("Whole body", value.empty())) {
    value.clear();
    changed = true;
  }
  const std::vector<BoneMask> masks = VisibleMasks();
  for (const BoneMask &mask : masks) {
    if (!mask.name.empty() && ImGui::Selectable(mask.name.c_str(), mask.name == value)) {
      value = mask.name;
      changed = true;
    }
  }
  ImGui::Separator();
  if (ImGui::Selectable(ICON_LC_PLUS "  New mask")) {
    AnimGraphAsset names;
    names.masks = masks;
    BoneMask created{.name = FreeMaskName(names, "mask")};
    value = created.name;
    new_masks_.push_back(std::move(created));
    changed = true;
  }
  ImGui::EndCombo();
  return changed;
}

void GraphFields::Draw(const FieldsInput &input) {
  input_ = &input;
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f * input.scale, 4.0f * input.scale));
  const GraphPath level = document_.Level();
  if (level.IsMachine()) {
    const u32 machine = level.steps.back();
    const GraphNode &node = *FindMachine(document_.Asset(), level);
    std::vector<u32> states = canvas_.SelectedNodes();
    std::erase_if(states, [&](u32 id) { return id >= node.states.size(); });
    const std::vector<u32> &links = canvas_.SelectedLinks();
    if (links.size() == 1u && links[0] < node.transitions.size() && states.empty()) {
      DrawTransition(machine, links[0]);
    } else if (!states.empty()) {
      DrawStates(machine, states);
    } else {
      DrawNode(machine);
    }
  } else {
    const std::vector<u32> &nodes = canvas_.SelectedNodes();
    const size_t count = FindGraph(document_.Asset(), level)->nodes.size();
    if (nodes.size() == 1u && nodes[0] < count) {
      DrawNode(nodes[0]);
    } else if (nodes.size() > 1u) {
      ImGui::TextDisabled("%zu nodes", nodes.size());
    } else {
      DrawVariables();
      DrawMasks();
    }
  }
  ImGui::PopStyleVar();
  input_ = nullptr;
}

void GraphFields::DrawNode(u32 id) {
  Node node = FindGraph(document_.Asset(), document_.Level())->nodes[id];
  ImGui::PushID(static_cast<int>(id));
  const NodeKindInfo info = KindInfo(node.kind);
  ImGui::Text("%.*s  %.*s", static_cast<int>(info.icon.size()), info.icon.data(),
              static_cast<int>(info.name.size()), info.name.data());
  if (node.kind != NodeKind::Result) {
    FieldLabel("Name");
    if (Text("name", node.name, "None")) {
      Commit("Rename Node", id, node);
    }
  }
  static constexpr auto kNumbers = {VarType::Float, VarType::Int};
  const auto weight = [&](const char *label) {
    FieldLabel(label);
    if (Variable("##weight", node.weight_var, kNumbers)) {
      Commit("Change Weight", id, node);
    }
  };
  switch (node.kind) {
  case NodeKind::Result:
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("The pose that the graph gives.");
    ImGui::PopTextWrapPos();
    break;
  case NodeKind::RefPose:
    break;
  case NodeKind::ClipSampler:
  case NodeKind::BlendSpace1D:
  case NodeKind::BlendSpace2D:
    DrawSourceFields(node, id);
    break;
  case NodeKind::Blend:
    weight("Weight of B");
    break;
  case NodeKind::Additive:
    weight("Weight");
    FieldLabel("Mask");
    if (Mask("##mask", node.mask)) {
      Commit("Change Mask", id, node);
    }
    break;
  case NodeKind::LayeredBlend: {
    const GraphPath level = document_.Level();
    for (u32 i = 0u; i < node.layers.size(); ++i) {
      ImGui::PushID(static_cast<int>(i));
      Heading("Layer " + std::to_string(i + 1u));
      ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x -
                      ImGui::GetFrameHeight());
      if (SmallButton("remove", ICON_LC_TRASH_2, "Remove the layer")) {
        Apply("Remove Layer", [&](GraphContent &content) -> VoidResult {
          RemoveLayer(content, level, id, i);
          return {};
        });
        ImGui::PopID();
        break; // the layers are others now
      }
      animation::LayerDesc &layer = node.layers[i];
      FieldLabel("Mask");
      if (Mask("##mask", layer.mask)) {
        Commit("Change Layer", id, node);
      }
      FieldLabel("Weight");
      if (Variable("##weight", layer.weight_var, kNumbers)) {
        Commit("Change Layer", id, node);
      }
      FieldLabel("Additive");
      if (ImGui::Checkbox("##additive", &layer.additive)) {
        Commit("Change Layer", id, node);
      }
      ImGui::PopID();
    }
    if (ImGui::Button(ICON_LC_PLUS "  Add layer")) {
      Apply("Add Layer", [&](GraphContent &content) -> VoidResult {
        AddLayer(content, level, id);
        return {};
      });
    }
    break;
  }
  case NodeKind::StateMachine: {
    FieldLabel("Starts in");
    const bool known = node.default_state < node.states.size();
    if (ImGui::BeginCombo("##default", known ? node.states[node.default_state].name.c_str() : "")) {
      for (u32 i = 0u; i < node.states.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        if (ImGui::Selectable(node.states[i].name.c_str(), i == node.default_state)) {
          node.default_state = i;
          Commit("Change Default State", id, node);
          document_.History().Seal();
        }
        ImGui::PopID();
      }
      ImGui::EndCombo();
    }
    ImGui::TextDisabled("%zu states, %zu transitions", node.states.size(), node.transitions.size());
    if (!document_.Level().IsMachine() && ImGui::Button("Open states")) {
      document_.SetLevel(document_.Level().Into(id));
    }
    break;
  }
  case NodeKind::TwoBoneIK:
  case NodeKind::FootIK:
  case NodeKind::LookAt:
  case NodeKind::Fabrik:
    DrawJoints(node, id);
    weight("Weight");
    break;
  }
  ImGui::PopID();
}

void GraphFields::DrawSourceFields(Node &node, u32 id) {
  static constexpr auto kNumbers = {VarType::Float, VarType::Int};
  if (node.kind == NodeKind::ClipSampler) {
    FieldLabel("Clip");
    if (Text("clip", node.clip, "None", input_->clips)) {
      Commit("Change Clip", id, node);
    }
  } else {
    FieldLabel(node.kind == NodeKind::BlendSpace2D ? "X axis" : "Axis");
    if (Variable("##x", node.x_var, kNumbers)) {
      Commit("Change Axis", id, node);
    }
    if (node.kind == NodeKind::BlendSpace2D) {
      FieldLabel("Y axis");
      if (Variable("##y", node.y_var, kNumbers)) {
        Commit("Change Axis", id, node);
      }
    }
  }
  FieldLabel("Loop");
  if (ImGui::Checkbox("##loop", &node.loop)) {
    Commit("Change Loop", id, node);
  }
  FieldLabel("Speed");
  if (Number("##speed", node.speed, 0.01f, -100.0f, 100.0f)) {
    Commit("Change Speed", id, node);
  }
  FieldLabel("Speed factor");
  if (Variable("##rate", node.rate_var, kNumbers)) {
    Commit("Change Speed Factor", id, node);
  }
  FieldLabel("Sync group");
  if (Text("sync", node.sync_group, "None")) {
    Commit("Change Sync Group", id, node);
  }
  FieldLabel("Root motion");
  if (ImGui::Checkbox("##root", &node.root_motion)) {
    Commit("Change Root Motion", id, node);
  }
  if (node.kind == NodeKind::ClipSampler) {
    return;
  }

  Heading("Clips");
  const bool plane = node.kind == NodeKind::BlendSpace2D;
  const f32 side = ImGui::GetFrameHeight();
  const f32 number = 52.0f * input_->scale;
  const f32 gap = ImGui::GetStyle().ItemSpacing.x;
  const size_t count = plane ? node.samples_2d.size() : node.samples_1d.size();
  for (size_t i = 0u; i < count; ++i) {
    ImGui::PushID(static_cast<int>(i));
    std::string &clip = plane ? node.samples_2d[i].clip : node.samples_1d[i].clip;
    const f32 rest = side + (number + gap) * (plane ? 2.0f : 1.0f) + gap;
    if (ImGui::BeginChild("clip", {-rest, side}, ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground)) {
      ImGui::SetNextItemWidth(-FLT_MIN);
      if (Text("clip", clip, "Clip", input_->clips)) {
        Commit("Change Clip", id, node);
      }
    }
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::SetNextItemWidth(number);
    if (Number("##x", plane ? node.samples_2d[i].x : node.samples_1d[i].threshold, 0.01f, -1.0e6f,
               1.0e6f)) {
      Commit("Move Clip", id, node);
    }
    if (plane) {
      ImGui::SameLine();
      ImGui::SetNextItemWidth(number);
      if (Number("##y", node.samples_2d[i].y, 0.01f, -1.0e6f, 1.0e6f)) {
        Commit("Move Clip", id, node);
      }
    }
    ImGui::SameLine();
    const bool removed = SmallButton("remove", ICON_LC_TRASH_2, "Remove the clip");
    if (removed) {
      if (plane) {
        EraseAt(node.samples_2d, i);
      } else {
        EraseAt(node.samples_1d, i);
      }
      Commit("Remove Clip", id, node);
      document_.History().Seal();
    }
    ImGui::PopID();
    if (removed) {
      return;
    }
  }
  if (ImGui::Button(ICON_LC_PLUS "  Add clip")) {
    if (plane) {
      node.samples_2d.emplace_back();
    } else {
      // Two clips at one place are a problem, so a new one goes behind the last.
      f32 last = -1.0f;
      for (const animation::BlendSample1D &sample : node.samples_1d) {
        last = std::max(last, sample.threshold);
      }
      node.samples_1d.push_back({.clip = {}, .threshold = last + 1.0f});
    }
    Commit("Add Clip", id, node);
    document_.History().Seal();
  }
}

void GraphFields::DrawJoints(Node &node, u32 id) {
  const auto joint = [&](const char *label, std::string &name) {
    FieldLabel(label);
    if (Text(label, name, "Joint", input_->joints)) {
      Commit("Change Joint", id, node);
    }
  };
  const auto vector = [&](const char *label, std::string &name) {
    FieldLabel(label);
    ImGui::PushID(label);
    if (Variable("##variable", name, {VarType::Vec3})) {
      Commit("Change Target", id, node);
    }
    ImGui::PopID();
  };
  const auto number = [&](const char *label, f32 &value, f32 speed, f32 max, const char *format) {
    FieldLabel(label);
    ImGui::PushID(label);
    if (Number("##number", value, speed, 0.0f, max, format)) {
      Commit("Change Limit", id, node);
    }
    ImGui::PopID();
  };
  switch (node.kind) {
  case NodeKind::TwoBoneIK:
    joint("Root joint", node.joint_a);
    joint("Middle joint", node.joint_b);
    joint("End joint", node.joint_c);
    vector("Target", node.target_var);
    vector("Pole", node.pole_var);
    break;
  case NodeKind::FootIK:
    joint("Left hip", node.joint_a);
    joint("Left knee", node.joint_b);
    joint("Left foot", node.joint_c);
    vector("Left target", node.target_var);
    joint("Right hip", node.joint_a2);
    joint("Right knee", node.joint_b2);
    joint("Right foot", node.joint_c2);
    vector("Right target", node.target_var2);
    vector("Pole", node.pole_var);
    number("Lock distance", node.foot_lock_distance, 0.005f, 100.0f, "%.3f m");
    number("Unlock speed", node.foot_unlock_speed, 0.05f, 1000.0f, "%.1f");
    break;
  case NodeKind::LookAt: {
    joint("Joint", node.joint_a);
    vector("Target", node.target_var);
    FieldLabel("Forward");
    if (ImGui::DragFloat3("##axis", &node.look_axis.x, 0.01f, -1.0f, 1.0f, "%.2f",
                          ImGuiSliderFlags_AlwaysClamp)) {
      Commit("Change Axis", id, node);
    }
    if (ImGui::IsItemDeactivated()) {
      document_.History().Seal();
    }
    f32 degrees = node.look_max_angle_rad * kDegrees;
    FieldLabel("Largest angle");
    if (Number("##angle", degrees, 0.5f, 0.0f, 180.0f, "%.0f\xC2\xB0")) {
      node.look_max_angle_rad = degrees / kDegrees;
      Commit("Change Limit", id, node);
    }
    break;
  }
  case NodeKind::Fabrik: {
    Heading("Chain, from the root");
    for (size_t i = 0u; i < node.chain_joints.size(); ++i) {
      ImGui::PushID(static_cast<int>(i));
      const f32 side = ImGui::GetFrameHeight();
      if (ImGui::BeginChild("joint", {-side - ImGui::GetStyle().ItemSpacing.x, side},
                            ImGuiChildFlags_None,
                            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground)) {
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (Text("joint", node.chain_joints[i], "Joint", input_->joints)) {
          Commit("Change Joint", id, node);
        }
      }
      ImGui::EndChild();
      ImGui::SameLine();
      const bool removed = SmallButton("remove", ICON_LC_TRASH_2, "Remove the joint");
      if (removed) {
        EraseAt(node.chain_joints, i);
        Commit("Remove Joint", id, node);
        document_.History().Seal();
      }
      ImGui::PopID();
      if (removed) {
        break;
      }
    }
    if (ImGui::Button(ICON_LC_PLUS "  Add joint")) {
      node.chain_joints.emplace_back();
      Commit("Add Joint", id, node);
      document_.History().Seal();
    }
    vector("Target", node.target_var);
    int iterations = static_cast<int>(node.fabrik_iterations);
    FieldLabel("Iterations");
    if (ImGui::DragInt("##iterations", &iterations, 0.1f, 1, 100, "%d",
                       ImGuiSliderFlags_AlwaysClamp)) {
      node.fabrik_iterations = static_cast<u32>(iterations);
      Commit("Change Limit", id, node);
    }
    if (ImGui::IsItemDeactivated()) {
      document_.History().Seal();
    }
    number("Tolerance", node.fabrik_tolerance, 0.0005f, 10.0f, "%.4f m");
    break;
  }
  default:
    break;
  }
}

void GraphFields::DrawStates(u32 machine, std::span<const u32> states) {
  if (states.size() > 1u) {
    ImGui::TextDisabled("%zu states", states.size());
    return;
  }
  const u32 index = states[0];
  const GraphPath level = document_.Level();
  const AnimGraphAsset &graph = *FindGraph(document_.Asset(), level);
  Node node = graph.nodes[machine];
  animation::StateDesc &state = node.states[index];
  ImGui::PushID(static_cast<int>(index));
  ImGui::TextUnformatted(ICON_LC_SQUARE "  State");
  FieldLabel("Name");
  if (Text("name", state.name, "None")) {
    Commit("Rename State", machine, node);
  }
  FieldLabel("Starts here");
  bool is_default = node.default_state == index;
  ImGui::BeginDisabled(is_default);
  if (ImGui::Checkbox("##default", &is_default)) {
    node.default_state = index;
    Commit("Change Default State", machine, node);
  }
  ImGui::EndDisabled();

  if (state.sub_graph_index < graph.sub_graphs.size()) {
    FieldLabel("Pose");
    if (ImGui::Button("Open its graph", {-FLT_MIN, 0.0f})) {
      document_.SetLevel(level.Into(state.sub_graph_index));
      ImGui::PopID();
      return;
    }
  } else {
    const u32 pose = InputOf(node, index);
    const auto title = [&](u32 id) {
      return std::string(NodeTitle(graph.nodes[id])) + "##" + std::to_string(id);
    };
    FieldLabel("Pose");
    if (ImGui::BeginCombo("##pose", pose < graph.nodes.size()
                                        ? std::string(NodeTitle(graph.nodes[pose])).c_str()
                                        : "None")) {
      if (ImGui::Selectable("None", pose == kNoNode)) {
        Apply("Change Pose", [&](GraphContent &content) -> VoidResult {
          Disconnect(content, level, machine, index);
          return {};
        });
      }
      for (u32 id = 0u; id < graph.nodes.size(); ++id) {
        if (id != machine && graph.nodes[id].kind != NodeKind::Result &&
            ImGui::Selectable(title(id).c_str(), id == pose)) {
          Apply("Change Pose",
                [&](GraphContent &content) { return Connect(content, level, id, machine, index); });
          break; // the graph is another one now
        }
      }
      ImGui::Separator();
      if (ImGui::Selectable(ICON_LC_PLUS "  A graph of its own")) {
        Apply("Nest Graph", [&](GraphContent &content) -> VoidResult {
          (void)NestGraph(content, level, index);
          return {};
        });
      }
      ImGui::EndCombo();
    }
  }

  Heading("Transitions");
  bool any = false;
  for (u32 i = 0u; i < node.transitions.size(); ++i) {
    const TransitionDesc &transition = node.transitions[i];
    if (transition.from != index && transition.to != index) {
      continue;
    }
    any = true;
    const auto name = [&](u32 id) {
      return id < node.states.size() ? node.states[id].name : std::string("Any state");
    };
    ImGui::PushID(static_cast<int>(i));
    ImGui::TextDisabled("%s " ICON_LC_ARROW_RIGHT " %s", name(transition.from).c_str(),
                        name(transition.to).c_str());
    ImGui::PopID();
  }
  if (!any) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("Drag from the pin at its right to another state to make one.");
    ImGui::PopTextWrapPos();
  }
  ImGui::PopID();
}

void GraphFields::DrawTransition(u32 machine, u32 index) {
  Node node = FindGraph(document_.Asset(), document_.Level())->nodes[machine];
  TransitionDesc &transition = node.transitions[index];
  const auto name = [&](u32 id) {
    return id < node.states.size() ? node.states[id].name : std::string("Any state");
  };
  ImGui::PushID(static_cast<int>(index));
  ImGui::Text("%s " ICON_LC_ARROW_RIGHT " %s", name(transition.from).c_str(),
              name(transition.to).c_str());
  FieldLabel("Duration");
  if (Number("##duration", transition.duration, 0.005f, 0.0f, 60.0f, "%.2f s")) {
    Commit("Change Duration", machine, node);
  }
  FieldLabel("Blend");
  int mode = static_cast<int>(transition.mode);
  if (ImGui::Combo("##mode", &mode, kModeNames.data(), static_cast<int>(kModeNames.size()))) {
    transition.mode = static_cast<animation::TransitionMode>(mode);
    Commit("Change Blend", machine, node);
    document_.History().Seal();
  }
  if (transition.from != TransitionDesc::kAnyState) {
    f32 percent = transition.exit_time * 100.0f;
    FieldLabel("Not before");
    if (Number("##exit", percent, 0.5f, 0.0f, 100.0f, "%.0f%% of the clip")) {
      transition.exit_time = percent / 100.0f;
      Commit("Change Exit Time", machine, node);
    }
  }
  DrawConditions(node, machine, index);
  ImGui::PopID();
}

void GraphFields::DrawConditions(Node &node, u32 machine, u32 index) {
  TransitionDesc &transition = node.transitions[index];
  Heading("When all of these hold");
  const std::vector<AnimVar> variables = VisibleVariables();
  static constexpr auto kAll = {VarType::Float, VarType::Int, VarType::Bool, VarType::Trigger};
  const f32 side = ImGui::GetFrameHeight();
  const f32 gap = ImGui::GetStyle().ItemSpacing.x;
  for (size_t i = 0u; i < transition.conditions.size(); ++i) {
    Condition &condition = transition.conditions[i];
    ImGui::PushID(static_cast<int>(i));
    ImGui::SetNextItemWidth(-(side + gap));
    if (Variable("##variable", condition.var, kAll)) {
      const auto found = std::ranges::find(variables, condition.var, &AnimVar::name);
      const VarType type = found != variables.end() ? found->type : VarType::Float;
      const std::span<const Compare> operators = OperatorsFor(type);
      if (std::ranges::find(operators, condition.op) == operators.end()) {
        condition.op = operators.front();
      }
      Commit("Change Condition", machine, node);
    }
    ImGui::SameLine();
    const bool removed = SmallButton("remove", ICON_LC_TRASH_2, "Remove the condition");
    if (removed) {
      EraseAt(transition.conditions, i);
      Commit("Remove Condition", machine, node);
      document_.History().Seal();
      ImGui::PopID();
      break;
    }
    const auto found = std::ranges::find(variables, condition.var, &AnimVar::name);
    const std::span<const Compare> operators =
        OperatorsFor(found != variables.end() ? found->type : VarType::Float);
    const bool number = operators.size() > 2u;
    const f32 width = ImGui::GetContentRegionAvail().x - side - gap;
    ImGui::SetNextItemWidth(number ? std::floor(width * 0.5f) : width);
    if (ImGui::BeginCombo("##operator", NameOf(condition.op))) {
      for (const Compare op : operators) {
        if (ImGui::Selectable(NameOf(op), op == condition.op)) {
          condition.op = op;
          Commit("Change Condition", machine, node);
          document_.History().Seal();
        }
      }
      ImGui::EndCombo();
    }
    if (number) {
      ImGui::SameLine();
      ImGui::SetNextItemWidth(width - std::floor(width * 0.5f) - gap);
      if (Number("##value", condition.value, 0.01f, -1.0e6f, 1.0e6f)) {
        Commit("Change Condition", machine, node);
      }
    }
    ImGui::PopID();
  }
  if (ImGui::Button(ICON_LC_PLUS "  Add condition")) {
    transition.conditions.emplace_back();
    Commit("Add Condition", machine, node);
    document_.History().Seal();
  }
}

void GraphFields::DrawVariables() {
  const GraphPath level = document_.Level();
  const AnimGraphAsset &graph = *FindGraph(document_.Asset(), level);
  const std::vector<AnimVar> variables = graph.variables;
  Heading("Variables");
  if (variables.empty()) {
    ImGui::TextDisabled("None yet");
  }
  // Puts one variable into the graph.
  const auto commit = [&](const char *label, size_t i, const AnimVar &changed) {
    Apply(
        label,
        [&](GraphContent &content) -> VoidResult {
          FindGraph(content.asset, level)->variables[i] = changed;
          return {};
        },
        LastItemKey());
  };
  const f32 side = ImGui::GetFrameHeight();
  const f32 gap = ImGui::GetStyle().ItemSpacing.x;
  for (size_t i = 0u; i < variables.size(); ++i) {
    AnimVar variable = variables[i];
    ImGui::PushID(static_cast<int>(i));
    const f32 width = ImGui::GetContentRegionAvail().x - side - gap;

    // A name is taken when the typing is done: on the way it might be that of another variable.
    std::array<char, 128> buffer{};
    std::memcpy(buffer.data(), variable.name.data(),
                std::min(variable.name.size(), buffer.size() - 1u));
    ImGui::SetNextItemWidth(std::floor(width * 0.6f));
    if (ImGui::InputTextWithHint("##name", "Name", buffer.data(), buffer.size())) {
      typed_name_ = buffer.data();
    }
    if (ImGui::IsItemDeactivatedAfterEdit() && typed_name_ != variable.name) {
      Apply("Rename Variable", [&](GraphContent &content) {
        return RenameVariable(*FindGraph(content.asset, level), static_cast<u32>(i), typed_name_);
      });
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(width - std::floor(width * 0.6f) - gap);
    int type = static_cast<int>(variable.type);
    if (ImGui::Combo("##type", &type, kTypeNames.data(), static_cast<int>(kTypeNames.size()))) {
      variable.type = static_cast<VarType>(type);
      commit("Change Variable", i, variable);
      document_.History().Seal();
    }
    ImGui::SameLine();
    if (SmallButton("remove", ICON_LC_TRASH_2, "Remove the variable")) {
      Apply("Remove Variable", [&](GraphContent &content) -> VoidResult {
        EraseAt(FindGraph(content.asset, level)->variables, i);
        return {};
      });
      ImGui::PopID();
      break;
    }

    const i32 at = input_->context != nullptr ? input_->context->VarIndex(variable.name) : -1;
    const bool live = at >= 0 && static_cast<size_t>(at) < input_->context->values.size();
    if (live) {
      const glm::vec4 now = input_->context->values[static_cast<size_t>(at)];
      char text[96];
      switch (variable.type) {
      case VarType::Bool:
        std::snprintf(text, sizeof(text), "%s", now.x != 0.0f ? "true" : "false");
        break;
      case VarType::Trigger:
        std::snprintf(text, sizeof(text), "%s",
                      input_->context->IsTriggerSet(variable.name) ? "set" : "not set");
        break;
      case VarType::Vec2:
        std::snprintf(text, sizeof(text), "%.2f, %.2f", now.x, now.y);
        break;
      case VarType::Vec3:
        std::snprintf(text, sizeof(text), "%.2f, %.2f, %.2f", now.x, now.y, now.z);
        break;
      default:
        std::snprintf(text, sizeof(text), "%.3f", now.x);
        break;
      }
      ImGui::PushStyleColor(ImGuiCol_Text, ToImVec4(input_->theme.colors.success));
      ImGui::Text(ICON_LC_ACTIVITY "  %s", text);
      ImGui::PopStyleColor();
    } else if (variable.type != VarType::Trigger) {
      FieldLabel("Starts as");
      bool changed = false;
      switch (variable.type) {
      case VarType::Bool: {
        bool value = variable.default_value.x != 0.0f;
        changed = ImGui::Checkbox("##default", &value);
        variable.default_value.x = value ? 1.0f : 0.0f;
        break;
      }
      case VarType::Vec2:
        changed =
            ImGui::DragFloat2("##default", &variable.default_value.x, 0.01f, 0.0f, 0.0f, "%.2f");
        break;
      case VarType::Vec3:
        changed =
            ImGui::DragFloat3("##default", &variable.default_value.x, 0.01f, 0.0f, 0.0f, "%.2f");
        break;
      default:
        changed = ImGui::DragFloat("##default", &variable.default_value.x,
                                   variable.type == VarType::Int ? 0.1f : 0.01f, 0.0f, 0.0f,
                                   variable.type == VarType::Int ? "%.0f" : "%.3f");
        if (variable.type == VarType::Int) {
          variable.default_value.x = std::round(variable.default_value.x);
        }
        break;
      }
      if (changed && std::isfinite(variable.default_value.x + variable.default_value.y +
                                   variable.default_value.z)) {
        commit("Change Default", i, variable);
      }
      if (ImGui::IsItemDeactivated()) {
        document_.History().Seal();
      }
    }
    ImGui::PopID();
  }
  if (ImGui::Button(ICON_LC_PLUS "  Add variable")) {
    Apply("Add Variable", [&](GraphContent &content) -> VoidResult {
      AnimGraphAsset &target = *FindGraph(content.asset, level);
      target.variables.push_back({.name = FreeVariableName(target, "variable")});
      return {};
    });
  }
}

void GraphFields::DrawMasks() {
  const GraphPath level = document_.Level();
  const std::vector<BoneMask> masks = FindGraph(document_.Asset(), level)->masks;
  Heading("Bone masks");
  if (masks.empty()) {
    ImGui::TextDisabled("None yet");
  }
  const f32 side = ImGui::GetFrameHeight();
  const f32 gap = ImGui::GetStyle().ItemSpacing.x;
  ImGui::PushID("masks");
  for (size_t i = 0u; i < masks.size(); ++i) {
    BoneMask mask = masks[i];
    const auto commit = [&](const char *label) {
      Apply(
          label,
          [&](GraphContent &content) -> VoidResult {
            FindGraph(content.asset, level)->masks[i] = mask;
            return {};
          },
          LastItemKey());
    };
    ImGui::PushID(static_cast<int>(i));
    std::array<char, 128> buffer{};
    std::memcpy(buffer.data(), mask.name.data(), std::min(mask.name.size(), buffer.size() - 1u));
    ImGui::SetNextItemWidth(-(side + gap));
    if (ImGui::InputTextWithHint("##name", "Name", buffer.data(), buffer.size())) {
      typed_name_ = buffer.data();
    }
    if (ImGui::IsItemDeactivatedAfterEdit() && typed_name_ != mask.name) {
      Apply("Rename Mask", [&](GraphContent &content) {
        return RenameMask(*FindGraph(content.asset, level), static_cast<u32>(i), typed_name_);
      });
    }
    ImGui::SameLine();
    if (SmallButton("remove", ICON_LC_TRASH_2, "Remove the mask")) {
      Apply("Remove Mask", [&](GraphContent &content) -> VoidResult {
        EraseAt(FindGraph(content.asset, level)->masks, i);
        return {};
      });
      ImGui::PopID();
      break;
    }
    FieldLabel("Other joints");
    if (Number("##others", mask.default_weight, 0.005f, 0.0f, 1.0f)) {
      commit("Change Mask");
    }
    const f32 number = 46.0f * input_->scale;
    bool removed = false;
    for (size_t j = 0u; j < mask.entries.size() && !removed; ++j) {
      animation::BoneMaskEntry &entry = mask.entries[j];
      ImGui::PushID(static_cast<int>(j));
      if (ImGui::BeginChild("joint", {-(number + 2.0f * side + 3.0f * gap), side},
                            ImGuiChildFlags_None,
                            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground)) {
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (Text("joint", entry.joint, "Joint", input_->joints)) {
          commit("Change Mask");
        }
      }
      ImGui::EndChild();
      ImGui::SameLine();
      ImGui::SetNextItemWidth(number);
      if (Number("##weight", entry.weight, 0.005f, 0.0f, 1.0f)) {
        commit("Change Mask");
      }
      ImGui::SameLine();
      if (ImGui::Checkbox("##below", &entry.include_descendants)) {
        commit("Change Mask");
        document_.History().Seal();
      }
      ImGui::SetItemTooltip("Also the joints below it");
      ImGui::SameLine();
      if (SmallButton("remove", ICON_LC_TRASH_2, "Remove the joint")) {
        EraseAt(mask.entries, j);
        commit("Change Mask");
        document_.History().Seal();
        removed = true;
      }
      ImGui::PopID();
    }
    if (!removed && ImGui::Button(ICON_LC_PLUS "  Add joint")) {
      mask.entries.emplace_back();
      commit("Change Mask");
      document_.History().Seal();
    }
    ImGui::PopID();
  }
  if (ImGui::Button(ICON_LC_PLUS "  Add mask")) {
    Apply("Add Mask", [&](GraphContent &content) -> VoidResult {
      AnimGraphAsset &target = *FindGraph(content.asset, level);
      target.masks.push_back({.name = FreeMaskName(target, "mask")});
      return {};
    });
  }
  ImGui::PopID();
}

} // namespace mosaic::editor
