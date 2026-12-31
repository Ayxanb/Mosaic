#pragma once

#include <functional>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/animation/anim_graph.hpp>
#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

#include "node_graph/graph_canvas.hpp"
#include "modules/editor_anim_graph/graph_document.hpp"
#include "modules/editor_theme/theme_tokens.hpp"

namespace mosaic::editor {

/// What the fields show besides the graph, for one frame.
struct FieldsInput {
  const ThemeTokens &theme;
  f32 scale = 1.0f;
  std::span<const std::string> clips{};  ///< Names to offer; any other can be typed.
  std::span<const std::string> joints{}; ///< The same.
  /// Of the entity that runs this graph; null when none does.
  const animation::AnimGraphContext *context = nullptr;
};

/// The column beside the canvas: the fields of the selected node, state or transition, only those
/// that its kind reads. Without a selection it shows the graph's variables and masks. Every change
/// is an edit of the document; those of one drag or one text are a single step.
class GraphFields {
public:
  /// `report` hears of edits that fail. All of them must outlive the fields.
  GraphFields(GraphDocument &document, GraphCanvas &canvas,
              std::function<void(const VoidResult &)> report);

  void Draw(const FieldsInput &input);

private:
  using Node = animation::GraphNode;
  using VarType = animation::VarType;

  void DrawNode(u32 id);
  void DrawSourceFields(Node &node, u32 id);
  void DrawJoints(Node &node, u32 id);
  void DrawStates(u32 machine, std::span<const u32> states);
  void DrawTransition(u32 machine, u32 transition);
  void DrawConditions(Node &node, u32 machine, u32 transition);
  void DrawVariables();
  void DrawMasks();

  void Heading(std::string_view title);
  [[nodiscard]] bool SmallButton(const char *id, const char *icon, const char *tooltip);
  /// These draw the control of a row and return true when the value was changed.
  [[nodiscard]] bool Text(const char *id, std::string &value, const char *hint = "",
                          std::span<const std::string> offers = {});
  [[nodiscard]] bool Number(const char *id, f32 &value, f32 speed, f32 min, f32 max,
                            const char *format = "%.2f");
  /// A list of the variables of these types, with one to create a new one.
  [[nodiscard]] bool Variable(const char *id, std::string &value,
                              std::initializer_list<VarType> types);
  /// A field for the name of a variable or mask. True once the user is done typing another one,
  /// which is then in typed_name_: on the way it might be that of another item.
  [[nodiscard]] bool Rename(std::string_view name);
  [[nodiscard]] bool Mask(std::string &value);

  /// Puts the changed node into the graph of the level. The change is one step with those of the
  /// same control before it, if the control was the last item drawn.
  void Commit(const char *label, u32 id, const Node &changed);
  void Apply(const char *label, const std::function<VoidResult(GraphContent &)> &change,
             u64 merge_key = 0u);
  template <typename T>
  [[nodiscard]] std::vector<T> Visible(std::vector<T> animation::AnimGraphAsset::*list) const;
  GraphDocument &document_;
  GraphCanvas &canvas_;
  std::function<void(const VoidResult &)> report_;
  const FieldsInput *input_ = nullptr; // while drawing
  std::string typed_name_{};           // of the variable or mask that is being renamed
  /// Created by a list while a node was edited, to go into the graph in the same step.
  std::vector<animation::AnimVar> new_variables_{};
  std::vector<animation::BoneMask> new_masks_{};
};

} // namespace mosaic::editor
