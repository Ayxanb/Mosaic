#pragma once

#include <memory>
#include <vector>

#include <mosaic/ai/behavior_tree.hpp>
#include <mosaic/base/defines.hpp>

#include "modules/editor_ai_debug/tree_picture.hpp"

namespace mosaic {
class App;
} // namespace mosaic

namespace mosaic::editor {

/// A picture of the behavior tree of the selected entity, with what runs in it, and the values of
/// its blackboard.
class BehaviorTreePanel {
public:
  /// `app` needs the services of editor.core and a ThemeService, and must outlive the panel.
  explicit BehaviorTreePanel(App &app) noexcept : app_(app) {}

  void Draw();

private:
  using Entry = base::StringMap<ai::Blackboard::Value>::value_type;

  void DrawTree(const ai::BehaviorTreeComponent &component);
  void DrawKeys(const ai::Blackboard &blackboard);

  App &app_;
  f32 scale_ = 1.0f;
  std::shared_ptr<const ai::BehaviorTree> arranged_{}; // what the picture shows
  TreePicture picture_{};
  std::vector<const Entry *> entries_{}; // of the blackboard being drawn
};

} // namespace mosaic::editor
