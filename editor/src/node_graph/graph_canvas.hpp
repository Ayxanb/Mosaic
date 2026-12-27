#pragma once

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <glm/vec2.hpp>
#include <imgui.h>

#include <mosaic/base/defines.hpp>

#include "modules/editor_theme/theme_tokens.hpp"

struct ImNodesContext;
struct ImNodesEditorContext;

namespace mosaic::editor {

/// Sizes of what the canvas draws, in units of an unscaled UI.
struct NodeMetrics {
  static constexpr f32 kWidth = 184.0f;
  static constexpr f32 kTitle = 30.0f;
  static constexpr f32 kRow = 22.0f;
  static constexpr f32 kBottom = 6.0f;
  static constexpr f32 kStateWidth = 150.0f;
  static constexpr f32 kStateHeight = 38.0f;
};

/// A canvas with nodes and links, drawn with ImNodes in the look of the editor. It holds the view
/// and the selection; the nodes are given to it anew in every frame, by index. Positions are in
/// units of an unscaled UI.
class GraphCanvas {
public:
  /// A node that stands for something without an index.
  static constexpr u32 kExtraNode = 0xFFFFFu;
  static constexpr u32 kMaxInputs = 1000u;

  struct Pin {
    u32 node = 0u;
    u32 input = 0u;
    bool is_output = false;
  };
  struct Input {
    std::string_view name{};
    bool connected = false;
  };
  enum class Mark : u8 { None, Warning, Error };
  struct Node {
    u32 id = 0u;
    glm::vec2 position{0.0f};
    glm::vec2 size{0.0f};
    std::string_view title{};
    std::string_view icon{};
    std::string_view detail{};       ///< One muted line, shown when there are no inputs.
    std::span<const Input> inputs{}; ///< A row for each.
    bool has_output = true;
    ImTextureID image{}; ///< A picture below the rows, a square as wide as `image_side`.
    f32 image_side = 0.0f;
    bool is_state = false; ///< One row with the title and a pin on either side.
    bool is_live = false;
    f32 progress = 0.0f; ///< 0 to 1 draws a bar at the bottom edge.
    Mark mark = Mark::None;
    std::string_view message{};        ///< Of the mark, as a tooltip.
    std::optional<glm::vec4> accent{}; ///< Optional 2px top accent strip color.
  };
  struct Link {
    u32 id = 0u; ///< Below 2^30.
    u32 source = 0u;
    u32 target = 0u;
    u32 input = 0u;
    bool is_quiet = false; ///< In the color of text rather than of a pose.
    bool is_live = false;
    std::optional<glm::vec4> color{}; ///< Instead of the colors above.
  };
  /// What the user did in a frame.
  struct Events {
    std::optional<std::pair<Pin, Pin>> connected{}; ///< From an output to an input.
    std::optional<Pin> dropped{};                   ///< A link from here ended on empty space.
    std::optional<u32> detached{};                  ///< A link was pulled off its input.
    std::optional<u32> opened{};                    ///< A node was double-clicked.
    std::optional<u32> hovered_link{};
    std::optional<glm::vec2> menu{};                ///< The right button was clicked here.
    std::vector<std::pair<u32, glm::vec2>> moved{}; ///< A drag ended; the new positions.
    std::vector<u32> cut_links{};                   ///< Links severed by Ctrl+RMB knife drag.
    bool delete_requested = false;                  ///< Selection micro-bar Delete clicked.
    bool duplicate_requested = false;               ///< Selection micro-bar Duplicate clicked.
  };

  GraphCanvas();
  ~GraphCanvas();
  GraphCanvas(const GraphCanvas &) = delete;
  GraphCanvas &operator=(const GraphCanvas &) = delete;

  /// Starts a canvas that fills the rest of the window. Nodes, links and End must follow.
  void Begin(const ThemeTokens &theme, f32 scale);
  void Add(const Node &node);
  void Add(const Link &link);
  [[nodiscard]] Events End();

  /// Forgets the selection and what is being dragged, because the indices have changed.
  void Reset();
  /// Selects these nodes, from the next End on.
  void Select(std::vector<u32> nodes) { select_ = std::move(nodes); }
  void ClearSelection();
  /// Moves the view, at the next End, so that the selection or else everything is in its middle.
  void Frame() noexcept { frame_ = true; }
  /// Selects and centers the view on `id` at the next End.
  void FocusNode(u32 id) {
    select_ = std::vector<u32>{id};
    frame_ = true;
  }

  [[nodiscard]] const std::vector<u32> &SelectedNodes() const noexcept { return nodes_; }
  [[nodiscard]] const std::vector<u32> &SelectedLinks() const noexcept { return links_; }
  [[nodiscard]] bool IsFocused() const noexcept { return focused_; }
  /// The position under the mouse, or the middle of the canvas while the mouse is elsewhere.
  [[nodiscard]] glm::vec2 PointerPosition() const noexcept { return pointer_; }
  /// The rectangle of the canvas on the screen, as of the last Begin.
  [[nodiscard]] ImVec2 ScreenMin() const noexcept { return min_; }
  [[nodiscard]] ImVec2 ScreenMax() const noexcept { return max_; }
  [[nodiscard]] ImVec2 ToScreen(glm::vec2 position) const noexcept;

private:
  struct ContextDeleter {
    void operator()(ImNodesContext *context) const noexcept;
    void operator()(ImNodesEditorContext *context) const noexcept;
  };

  void ApplyStyle(const ThemeTokens &theme) const;
  void DrawDots() const;
  void ReadSelection();
  void MoveView();

  std::unique_ptr<ImNodesContext, ContextDeleter> context_{};
  std::unique_ptr<ImNodesEditorContext, ContextDeleter> editor_{};
  const ThemeTokens *theme_ = nullptr; // between Begin and End
  f32 scale_ = 1.0f;
  bool space_held_ = false; // ImNodes keeps a pointer to it
  bool dragging_ = false;
  bool focused_ = false;
  bool frame_ = false;
  glm::vec2 pointer_{0.0f};
  ImVec2 min_{};
  ImVec2 max_{};
  ImVec2 panning_{};
  std::string tooltip_{};
  bool cutting_ = false;
  ImVec2 cut_start_{};
  struct Shown {
    u32 id = 0u;
    glm::vec2 position{0.0f};
    glm::vec2 size{0.0f};
    bool is_state = false;
  };
  struct ShownLink {
    u32 id = 0u;
    u32 source = 0u;
    u32 target = 0u;
    u32 input = 0u;
  };
  std::vector<Shown> shown_{};
  std::vector<ShownLink> shown_links_{};
  std::vector<u32> nodes_{};
  std::vector<u32> links_{};
  std::optional<std::vector<u32>> select_{};
};

} // namespace mosaic::editor
