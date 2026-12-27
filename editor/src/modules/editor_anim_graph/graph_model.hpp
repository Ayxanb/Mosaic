#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <glm/vec2.hpp>

#include <mosaic/animation/anim_graph.hpp>
#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

namespace mosaic::editor {

/// An input that nothing is connected to, where a later one is. The engine reports it as an error.
inline constexpr u32 kNoNode = U32_MAX;

/// A level of a graph that is edited on its own: the graph itself, the states of one of its state
/// machines, or a graph nested in a state. The steps alternate between the node of a state machine
/// and an index into the sub_graphs of the graph with that machine.
struct GraphPath {
  std::vector<u32> steps{};

  [[nodiscard]] bool IsMachine() const noexcept { return steps.size() % 2u == 1u; }
  [[nodiscard]] GraphPath Into(u32 step) const;
  bool operator==(const GraphPath &) const = default;
};

/// Where things are on the canvas, in units of an unscaled UI. Not part of the engine's format.
struct NodePlace {
  glm::vec2 position{0.0f};
  glm::vec2 any_state{0.0f};       ///< Of a state machine: the node that stands for any state.
  std::vector<glm::vec2> states{}; ///< Parallel to GraphNode::states.
  bool operator==(const NodePlace &) const = default;
};
struct GraphPlaces {
  std::vector<NodePlace> nodes{};        ///< Parallel to AnimGraphAsset::nodes.
  std::vector<GraphPlaces> sub_graphs{}; ///< Parallel to AnimGraphAsset::sub_graphs.
  bool operator==(const GraphPlaces &) const = default;
};

struct GraphContent {
  animation::AnimGraphAsset asset{};
  GraphPlaces places{};
};

struct NodeKindInfo {
  std::string_view name{}; ///< "Blend space 1D"
  std::string_view icon{};
};
[[nodiscard]] NodeKindInfo KindInfo(animation::NodeKind kind) noexcept;
/// Every kind that can be added, in the order to list them. A graph has exactly one Result.
[[nodiscard]] std::span<const animation::NodeKind> AddableKinds() noexcept;
/// The node's own name, or that of its kind.
[[nodiscard]] std::string_view NodeTitle(const animation::GraphNode &node) noexcept;

/// How many inputs a node offers, connected or not.
[[nodiscard]] u32 InputCount(const animation::GraphNode &node) noexcept;
/// "A", "Base", the name of a state.
[[nodiscard]] std::string InputName(const animation::GraphNode &node, u32 slot);
/// kNoNode when nothing is connected.
[[nodiscard]] u32 InputOf(const animation::GraphNode &node, u32 slot) noexcept;

/// The graph of a level; for the states of a machine, the one that the machine is in. Null when the
/// path leads nowhere.
[[nodiscard]] const animation::AnimGraphAsset *FindGraph(const animation::AnimGraphAsset &root,
                                                         const GraphPath &level) noexcept;
[[nodiscard]] animation::AnimGraphAsset *FindGraph(animation::AnimGraphAsset &root,
                                                   const GraphPath &level) noexcept;
/// The state machine of a level of states; null for other levels and for wrong paths.
[[nodiscard]] const animation::GraphNode *FindMachine(const animation::AnimGraphAsset &root,
                                                      const GraphPath &level) noexcept;
[[nodiscard]] animation::GraphNode *FindMachine(animation::AnimGraphAsset &root,
                                                const GraphPath &level) noexcept;
/// The places that belong to FindGraph and FindMachine.
[[nodiscard]] const GraphPlaces *FindPlaces(const GraphPlaces &root,
                                            const GraphPath &level) noexcept;
[[nodiscard]] GraphPlaces *FindPlaces(GraphPlaces &root, const GraphPath &level) noexcept;
[[nodiscard]] bool LevelExists(const animation::AnimGraphAsset &root,
                               const GraphPath &level) noexcept;

// Edits. Each keeps the places parallel to the asset and every index in it right. A level must
// exist and, by its kind, hold nodes or states.

/// A graph with a Result node only.
[[nodiscard]] GraphContent MakeEmptyGraph();
/// Returns the index of the new node.
u32 AddNode(GraphContent &content, const GraphPath &level, animation::NodeKind kind,
            glm::vec2 position);
/// Leaves out the Result node. Sub graphs that only the removed nodes used go with them.
void RemoveNodes(GraphContent &content, const GraphPath &level, std::span<const u32> nodes);
/// Replaces what the input was connected to. Fails when the graph would get a cycle.
[[nodiscard]] VoidResult Connect(GraphContent &content, const GraphPath &level, u32 source,
                                 u32 node, u32 slot);
void Disconnect(GraphContent &content, const GraphPath &level, u32 node, u32 slot);
void AddLayer(GraphContent &content, const GraphPath &level, u32 node);
void RemoveLayer(GraphContent &content, const GraphPath &level, u32 node, u32 layer);

/// Returns the index of the new state.
u32 AddState(GraphContent &content, const GraphPath &level, glm::vec2 position);
void RemoveStates(GraphContent &content, const GraphPath &level, std::span<const u32> states);
/// Returns the index of the new transition. `from` may be TransitionDesc::kAnyState.
u32 AddTransition(GraphContent &content, const GraphPath &level, u32 from, u32 to);
void RemoveTransitions(GraphContent &content, const GraphPath &level, std::span<const u32> which);
/// Gives a state an empty graph of its own, which then makes its pose. Returns the index of the
/// graph; the one it already has, if it has one.
u32 NestGraph(GraphContent &content, const GraphPath &level, u32 state);

/// A name that no variable (or mask) of the graph has, made from `base`.
[[nodiscard]] std::string FreeVariableName(const animation::AnimGraphAsset &graph,
                                           std::string_view base);
[[nodiscard]] std::string FreeMaskName(const animation::AnimGraphAsset &graph,
                                       std::string_view base);
/// Also renames it wherever the graph and its nested graphs refer to it. A nested graph with a
/// variable of that name keeps its own. Fails when the name is empty or used.
[[nodiscard]] VoidResult RenameVariable(animation::AnimGraphAsset &graph, u32 variable,
                                        std::string_view name);
[[nodiscard]] VoidResult RenameMask(animation::AnimGraphAsset &graph, u32 mask,
                                    std::string_view name);

/// Copied nodes or states, with the graphs nested in them and the variables and masks they use.
struct GraphClip {
  bool is_states = false;
  /// The nodes; for states, one state machine with them and the transitions between them.
  GraphContent content{};

  [[nodiscard]] bool IsEmpty() const noexcept { return content.asset.nodes.empty(); }
};
/// Leaves out the Result node, and connections to what is not copied.
[[nodiscard]] GraphClip Copy(const GraphContent &content, const GraphPath &level,
                             std::span<const u32> items);
/// Returns the new nodes or states; empty when the clip does not fit the level. Variables and masks
/// that the graph lacks are added.
std::vector<u32> Paste(GraphContent &content, const GraphPath &level, const GraphClip &clip,
                       glm::vec2 offset);

struct GraphProblem {
  animation::IssueSeverity severity = animation::IssueSeverity::Warning;
  GraphPath level{};
  u32 node = kNoNode; ///< In the graph of the level; kNoNode for the whole graph.
  std::string message{};
};
/// What animation::ValidateGraph says of the graph and of every graph nested in it, each with its
/// own level. A nested graph may use the variables and masks of those around it.
[[nodiscard]] std::vector<GraphProblem> FindProblems(const animation::AnimGraphAsset &asset);

} // namespace mosaic::editor
