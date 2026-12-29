#include "node_graph/graph_canvas.hpp"

#include <algorithm>
#include <format>
#include <array>
#include <cmath>

#include <IconsLucide.h>
#include <glm/common.hpp>
#include <imnodes.h>

#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/ui_motion.hpp"

namespace mosaic::editor {

namespace {

constexpr f32 kSmallestZoom = 0.35f;
constexpr f32 kLargestZoom = 1.75f;
constexpr f32 kZoomStep = 1.15f;    // per notch of the wheel
constexpr f32 kFrameMargin = 24.0f; // around what is framed, at a zoom of 1

constexpr ImVec2 kPadding{10.0f, 6.0f};
constexpr f32 kDotSpacing = 24.0f;
constexpr int kInputBits = 11; // the lowest tells outputs apart

[[nodiscard]] int PinId(GraphCanvas::Pin pin) noexcept {
  return static_cast<int>((pin.node << kInputBits) | (pin.input << 1u) | (pin.is_output ? 1u : 0u));
}
[[nodiscard]] GraphCanvas::Pin PinOf(int id) noexcept {
  const u32 bits = static_cast<u32>(id);
  return {.node = bits >> kInputBits,
          .input = (bits & ((1u << kInputBits) - 1u)) >> 1u,
          .is_output = (bits & 1u) != 0u};
}

[[nodiscard]] ImU32 Color(const glm::vec4 &color, f32 alpha = 1.0f) noexcept {
  return ToImU32({color.r, color.g, color.b, color.a * alpha});
}

// Cuts the text off where the width ends, with dots.
void Text(ImVec2 at, f32 width, ImU32 color, std::string_view text) {
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  const char *const begin = text.data();
  const char *end = begin + text.size();
  if (ImGui::CalcTextSize(begin, end).x > width) {
    const f32 dots = ImGui::CalcTextSize("...").x;
    while (end > begin && ImGui::CalcTextSize(begin, end).x > width - dots) {
      --end;
    }
    // Not in the middle of a character.
    while (end > begin && (static_cast<unsigned char>(*end) & 0xC0u) == 0x80u) {
      --end;
    }
    draw_list.AddText({at.x + ImGui::CalcTextSize(begin, end).x, at.y}, color, "...");
  }
  draw_list.AddText(at, color, begin, end);
}

[[nodiscard]] f32 Cross2(ImVec2 a, ImVec2 b, ImVec2 c) noexcept {
  return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

[[nodiscard]] bool SegmentsIntersect(ImVec2 a, ImVec2 b, ImVec2 c, ImVec2 d) noexcept {
  const f32 d1 = Cross2(a, b, c);
  const f32 d2 = Cross2(a, b, d);
  const f32 d3 = Cross2(c, d, a);
  const f32 d4 = Cross2(c, d, b);
  return ((d1 > 0.0f && d2 < 0.0f) || (d1 < 0.0f && d2 > 0.0f)) &&
         ((d3 > 0.0f && d4 < 0.0f) || (d3 < 0.0f && d4 > 0.0f));
}

} // namespace

void GraphCanvas::ContextDeleter::operator()(ImNodesContext *context) const noexcept {
  ImNodes::DestroyContext(context);
}
void GraphCanvas::ContextDeleter::operator()(ImNodesEditorContext *context) const noexcept {
  ImNodes::EditorContextFree(context);
}

GraphCanvas::GraphCanvas() : context_(ImNodes::CreateContext()) {
  ImNodes::SetCurrentContext(context_.get());
  editor_.reset(ImNodes::EditorContextCreate());
  ImNodes::GetIO().EmulateThreeButtonMouse.Modifier = &space_held_;
}

GraphCanvas::~GraphCanvas() {
  ImNodes::SetCurrentContext(context_.get());
  editor_.reset();
}

void GraphCanvas::Reset() {
  ImNodes::SetCurrentContext(context_.get());
  // ImNodes keeps indices into its own pools for what is selected and dragged.
  editor_.reset(ImNodes::EditorContextCreate());
  ImNodes::EditorContextSet(editor_.get());
  ImNodes::EditorContextResetPanning(panning_);
  dragging_ = false;
  nodes_.clear();
  links_.clear();
}

void GraphCanvas::ClearSelection() {
  ImNodes::SetCurrentContext(context_.get());
  ImNodes::EditorContextSet(editor_.get());
  ImNodes::ClearNodeSelection();
  ImNodes::ClearLinkSelection();
  nodes_.clear();
  links_.clear();
}

ImVec2 GraphCanvas::ToScreen(glm::vec2 position) const noexcept {
  return {min_.x + panning_.x + position.x * scale_, min_.y + panning_.y + position.y * scale_};
}

glm::vec2 GraphCanvas::ToPosition(ImVec2 screen) const noexcept {
  return {(screen.x - min_.x - panning_.x) / scale_, (screen.y - min_.y - panning_.y) / scale_};
}

void GraphCanvas::ApplyStyle(const ThemeTokens &theme) const {
  const ThemeTokens::Colors &colors = theme.colors;
  ImNodesStyle &style = ImNodes::GetStyle();
  style.Flags = ImNodesStyleFlags_NodeOutline;
  style.NodeCornerRounding = theme.geometry.control_rounding_px * scale_;
  style.NodePadding = {kPadding.x * scale_, kPadding.y * scale_};
  style.NodeBorderThickness = std::max(1.0f, std::floor(scale_));
  style.LinkThickness = 2.0f * scale_;
  style.LinkLineSegmentsPerLength = 0.1f / scale_;
  style.LinkHoverDistance = 7.0f * scale_;
  style.PinCircleRadius = 4.0f * scale_;
  style.PinHoverRadius = 11.0f * scale_;
  style.PinLineThickness = 1.5f * scale_;
  style.PinOffset = 0.0f;

  const ImU32 surface = ImGui::GetColorU32(ImGuiCol_PopupBg);
  style.Colors[ImNodesCol_NodeBackground] = surface;
  style.Colors[ImNodesCol_NodeBackgroundHovered] = surface;
  style.Colors[ImNodesCol_NodeBackgroundSelected] = surface;
  style.Colors[ImNodesCol_TitleBar] = Color(colors.text_muted, 0.10f);
  style.Colors[ImNodesCol_TitleBarHovered] = Color(colors.text_muted, 0.18f);
  style.Colors[ImNodesCol_TitleBarSelected] = Color(colors.accent, 0.22f);
  style.Colors[ImNodesCol_Link] = Color(colors.accent, 0.75f);
  style.Colors[ImNodesCol_LinkHovered] = Color(colors.accent_hover);
  style.Colors[ImNodesCol_LinkSelected] = Color(colors.text_primary);
  style.Colors[ImNodesCol_Pin] = Color(colors.accent);
  style.Colors[ImNodesCol_PinHovered] = Color(colors.text_primary);
  style.Colors[ImNodesCol_BoxSelector] = Color(colors.accent, 0.12f);
  style.Colors[ImNodesCol_BoxSelectorOutline] = Color(colors.accent, 0.7f);
  style.Colors[ImNodesCol_GridBackground] = 0u;
}

void GraphCanvas::DrawDots() const {
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  const ImU32 color = Color(theme_->colors.text_muted, 0.22f);
  const f32 spacing = kDotSpacing * scale_;
  const f32 side = std::max(1.0f, std::round(1.5f * scale_));
  const auto first = [&](f32 min, f32 offset) {
    const f32 rest = std::fmod(offset, spacing);
    return min + (rest < 0.0f ? rest + spacing : rest);
  };
  draw_list.PushClipRect(min_, max_, true);
  for (f32 y = first(min_.y, panning_.y); y < max_.y; y += spacing) {
    for (f32 x = first(min_.x, panning_.x); x < max_.x; x += spacing) {
      const ImVec2 at(std::floor(x), std::floor(y));
      draw_list.AddRectFilled(at, {at.x + side, at.y + side}, color);
    }
  }
  draw_list.PopClipRect();
}

void GraphCanvas::Begin(const ThemeTokens &theme, f32 scale) {
  ImNodes::SetCurrentContext(context_.get());
  ImNodes::EditorContextSet(editor_.get());
  theme_ = &theme;
  space_held_ = focused_ && !ImGui::GetIO().WantTextInput && ImGui::IsKeyDown(ImGuiKey_Space);
  min_ = ImGui::GetCursorScreenPos();
  const ImVec2 size = ImGui::GetContentRegionAvail();
  max_ = {min_.x + std::max(size.x, 1.0f), min_.y + std::max(size.y, 1.0f)};
  UpdateView(scale);
  ApplyStyle(theme);
  DrawDots();
  shown_.clear();
  shown_links_.clear();
  tooltip_.clear();
  ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);
  ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * zoom_);
  ImNodes::BeginNodeEditor();
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
}

void GraphCanvas::Add(const Node &node) {
  const ThemeTokens::Colors &colors = theme_->colors;
  const int id = static_cast<int>(node.id);
  if (!dragging_) {
    ImNodes::SetNodeGridSpacePos(id, {node.position.x * scale_, node.position.y * scale_});
  }
  shown_.push_back({node.id, node.position, node.size, node.is_state});

  const bool selected = std::ranges::find(nodes_, node.id) != nodes_.end();
  const ImU32 outline = node.is_live ? Color(colors.success)
                        : selected   ? Color(colors.accent)
                                     : Color(colors.text_muted, 0.38f);
  ImNodes::PushColorStyle(ImNodesCol_NodeOutline, outline);
  if (node.is_state) {
    ImNodes::PushColorStyle(ImNodesCol_Pin, Color(colors.text_muted));
  }
  ImNodes::BeginNode(id);

  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  const ImU32 text = Color(colors.text_primary);
  const ImU32 muted = Color(colors.text_muted);
  const f32 width = std::floor((node.size.x - 2.0f * kPadding.x) * scale_);
  const f32 line = ImGui::GetTextLineHeight();
  const auto title = [&](f32 height) {
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const f32 y = std::floor(at.y + (height - line) * 0.5f);
    f32 left = at.x;
    f32 right = at.x + width;
    if (!node.icon.empty()) {
      draw_list.AddText({left, y}, node.is_live ? Color(colors.success) : muted, node.icon.data(),
                        node.icon.data() + node.icon.size());
      left += 22.0f * scale_;
    }
    if (node.mark != Mark::None) {
      right -= 18.0f * scale_;
      draw_list.AddText({right + 2.0f * scale_, y},
                        Color(node.mark == Mark::Error ? colors.danger : colors.warning),
                        ICON_LC_TRIANGLE_ALERT);
    }
    Text({left, y}, right - left, text, node.title);
  };
  // A row with an input at its left end and the output at its right one, which share it.
  const auto row = [&](f32 height, std::optional<u32> input, bool output, const auto &content) {
    const ImVec2 at = ImGui::GetCursorPos();
    content(height);
    if (input) {
      const bool connected = node.is_state || node.inputs[*input].connected;
      ImNodes::PushAttributeFlag(node.is_state
                                     ? ImNodesAttributeFlags_None
                                     : ImNodesAttributeFlags_EnableLinkDetachWithDragClick);
      ImNodes::BeginInputAttribute(PinId({node.id, *input, false}),
                                   connected ? ImNodesPinShape_CircleFilled
                                             : ImNodesPinShape_Circle);
      ImGui::Dummy({width, height});
      ImNodes::EndInputAttribute();
      ImNodes::PopAttributeFlag();
      ImGui::SetCursorPos(at);
    }
    if (output) {
      ImNodes::BeginOutputAttribute(PinId({node.id, 0u, true}));
      ImGui::Dummy({width, height});
      ImNodes::EndOutputAttribute();
      ImGui::SetCursorPos(at);
    }
    ImGui::Dummy({width, height});
  };

  if (node.is_state) {
    const f32 height = std::floor((node.size.y - 2.0f * kPadding.y) * scale_);
    const bool is_extra = node.id == kExtraNode;
    row(height, is_extra ? std::nullopt : std::optional(0u), node.has_output, title);
  } else {
    ImNodes::BeginNodeTitleBar();
    const f32 height = std::floor((NodeMetrics::kTitle - 2.0f * kPadding.y) * scale_);
    title(height);
    ImGui::Dummy({width, height});
    ImNodes::EndNodeTitleBar();
    const f32 row_height = std::floor(NodeMetrics::kRow * scale_);
    const u32 rows = std::max(static_cast<u32>(node.inputs.size()), 1u);
    for (u32 i = 0u; i < rows; ++i) {
      const bool has_input = i < node.inputs.size();
      const std::string_view label = has_input ? node.inputs[i].name : node.detail;
      row(row_height, has_input ? std::optional(i) : std::nullopt, i == 0u && node.has_output,
          [&](f32 height_of_row) {
            const ImVec2 at = ImGui::GetCursorScreenPos();
            Text({at.x, std::floor(at.y + (height_of_row - line) * 0.5f)}, width, muted, label);
          });
    }
    if (node.image_side > 0.0f) {
      const f32 side = std::floor(node.image_side * scale_);
      const ImVec2 at = ImGui::GetCursorScreenPos();
      const ImVec2 min_at(at.x + std::floor((width - side) * 0.5f), at.y);
      const ImVec2 max_at(min_at.x + side, min_at.y + side);
      if (node.image != ImTextureID_Invalid) {
        draw_list.AddImage(node.image, min_at, max_at);
      } else {
        draw_list.AddRect(min_at, max_at, Color(colors.text_muted, 0.35f));
      }
      ImGui::Dummy({width, side});
    }
  }
  ImNodes::EndNode();

  const ImVec2 min = ToScreen(node.position);
  if (!node.is_state && (node.accent || node.is_live || selected)) {
    const f32 inset = std::max(theme_->geometry.control_rounding_px * scale_, 3.0f);
    const ImU32 strip_col = node.is_live  ? Color(colors.success)
                            : node.accent ? Color(*node.accent)
                                          : Color(colors.accent);
    const f32 strip_h = std::max(2.0f * scale_, 2.0f);
    draw_list.AddRectFilled({min.x + inset, min.y + 1.0f},
                            {min.x + node.size.x * scale_ - inset, min.y + 1.0f + strip_h},
                            strip_col, strip_h * 0.5f);
  }
  if (node.progress > 0.0f) {
    const f32 bottom = min.y + node.size.y * scale_;
    draw_list.AddRectFilled(
        {min.x + kPadding.x * scale_, bottom - 4.0f * scale_},
        {min.x + (kPadding.x * scale_) + width * node.progress, bottom - 2.0f * scale_},
        Color(colors.success), scale_);
  }
  if (!node.message.empty() && !dragging_ && ImGui::IsWindowHovered() &&
      ImGui::IsMouseHoveringRect(min,
                                 {min.x + node.size.x * scale_, min.y + node.size.y * scale_})) {
    tooltip_ = node.message;
  }
  if (node.is_state) {
    ImNodes::PopColorStyle();
  }
  ImNodes::PopColorStyle();
}

void GraphCanvas::Add(const Link &link) {
  const ThemeTokens::Colors &colors = theme_->colors;
  shown_links_.push_back({link.id, link.source, link.target, link.input});
  const bool colored = link.is_live || link.is_quiet || link.color;
  if (colored) {
    ImNodes::PushColorStyle(ImNodesCol_Link, link.color     ? Color(*link.color)
                                             : link.is_live ? Color(colors.success)
                                                            : Color(colors.text_muted, 0.6f));
  }
  if (link.is_live) {
    ImNodes::PushStyleVar(ImNodesStyleVar_LinkThickness, 3.0f * scale_);
  }
  ImNodes::Link(static_cast<int>(link.id), PinId({link.source, 0u, true}),
                PinId({link.target, link.input, false}));
  if (link.is_live) {
    ImNodes::PopStyleVar();
  }
  if (colored) {
    ImNodes::PopColorStyle();
  }
}

void GraphCanvas::ReadSelection() {
  const auto read = [](std::vector<u32> &into, int count, void (*get)(int *)) {
    std::vector<int> ids(static_cast<size_t>(std::max(count, 0)));
    if (!ids.empty()) {
      get(ids.data());
    }
    into.assign(ids.begin(), ids.end());
    std::ranges::sort(into);
  };
  read(nodes_, ImNodes::NumSelectedNodes(), &ImNodes::GetSelectedNodes);
  read(links_, ImNodes::NumSelectedLinks(), &ImNodes::GetSelectedLinks);
}

void GraphCanvas::MoveView(Framing how) {
  glm::vec2 min(1.0e9f);
  glm::vec2 max(-1.0e9f);
  for (const Shown &node : shown_) {
    if (nodes_.empty() || std::ranges::find(nodes_, node.id) != nodes_.end()) {
      min = glm::min(min, node.position);
      max = glm::max(max, node.position + node.size);
    }
  }
  if (min.x > max.x) {
    return;
  }
  const glm::vec2 view(max_.x - min_.x, max_.y - min_.y);
  const glm::vec2 room = glm::max(view / ui_scale_ - 2.0f * kFrameMargin, glm::vec2(1.0f));
  const glm::vec2 fit = room / glm::max(max - min, glm::vec2(1.0f));
  zoom_to_ = std::clamp(std::min(fit.x, fit.y), kSmallestZoom, 1.0f);
  center_to_ = (min + max) * 0.5f;
  if (how == Framing::Jump) {
    zoom_ = zoom_to_;
    scale_ = ui_scale_ * zoom_;
    const glm::vec2 panning = glm::floor(view * 0.5f - *center_to_ * scale_);
    center_to_.reset();
    panning_ = {panning.x, panning.y};
    ImNodes::EditorContextResetPanning(panning_);
  }
}

// Takes over how the user has panned, and moves on towards where the view is heading.
void GraphCanvas::UpdateView(f32 ui_scale) {
  const ImVec2 now = ImNodes::EditorContextGetPanning();
  if (std::abs(now.x - panning_.x) + std::abs(now.y - panning_.y) > 0.5f) {
    center_to_.reset();
  }
  panning_ = now;
  ui_scale_ = ui_scale;
  if (!dragging_) {
    zoom_ = Damp(zoom_, zoom_to_, kSlideSpeed, MotionDelta());
  }
  const f32 scale = ui_scale_ * zoom_;
  const glm::vec2 half((max_.x - min_.x) * 0.5f, (max_.y - min_.y) * 0.5f);
  if (center_to_) {
    glm::vec2 center = (half - glm::vec2(panning_.x, panning_.y)) / scale_;
    center.x = Damp(center.x, center_to_->x, kSlideSpeed, MotionDelta());
    center.y = Damp(center.y, center_to_->y, kSlideSpeed, MotionDelta());
    panning_ = {half.x - center.x * scale, half.y - center.y * scale};
    if (center == *center_to_ && zoom_ == zoom_to_) {
      center_to_.reset();
    }
  } else if (scale != scale_) {
    const f32 ratio = scale / scale_;
    panning_ = {anchor_.x - (anchor_.x - panning_.x) * ratio,
                anchor_.y - (anchor_.y - panning_.y) * ratio};
  }
  scale_ = scale;
  ImNodes::EditorContextResetPanning(panning_);
}

GraphCanvas::Events GraphCanvas::End() {
  Events events;
  // ImNodes draws in a child window, so these are asked while it is the current one.
  focused_ = ImGui::IsWindowFocused();
  const bool hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
  ImGui::PopStyleVar();
  ImNodes::EndNodeEditor();
  ImGui::PopFont();
  ImGui::PopStyleVar();

  const auto valid = [](int id) { return static_cast<u32>(id); };
  if (select_) {
    ImNodes::ClearNodeSelection();
    ImNodes::ClearLinkSelection();
    for (const u32 node : *select_) {
      if (std::ranges::find(shown_, node, &Shown::id) != shown_.end()) {
        ImNodes::SelectNode(static_cast<int>(node));
      }
    }
    select_.reset();
  }
  ReadSelection();

  const ImGuiIO &io = ImGui::GetIO();
  const ImVec2 at =
      hovered ? io.MousePos : ImVec2((min_.x + max_.x) * 0.5f, (min_.y + max_.y) * 0.5f);
  pointer_ = ToPosition(at);

  int first = 0;
  int second = 0;
  if (ImNodes::IsLinkCreated(&first, &second)) {
    Pin from = PinOf(first);
    Pin to = PinOf(second);
    if (!from.is_output) {
      std::swap(from, to);
    }
    if (from.is_output && !to.is_output) {
      events.connected = {from, to};
    }
  } else if (ImNodes::IsLinkDropped(&first, false)) {
    events.dropped = PinOf(first);
  }
  if (ImNodes::IsLinkDestroyed(&first)) {
    events.detached = valid(first);
  }
  if (ImNodes::IsLinkHovered(&first)) {
    events.hovered_link = valid(first);
  }
  if (ImNodes::IsNodeHovered(&first) && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
    events.opened = valid(first);
  }
  // Ctrl+RMB drag knife-cuts across any crossed links; plain RMB click opens the context menu.
  if (hovered && io.KeyCtrl && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
    cutting_ = true;
    cut_start_ = io.MousePos;
  }
  if (cutting_) {
    ImDrawList &fg = *ImGui::GetForegroundDrawList();
    fg.PushClipRect(min_, max_, true);
    fg.AddLine(cut_start_, io.MousePos, Color(theme_->colors.danger, 0.9f), 2.0f * scale_);
    fg.PopClipRect();
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
      cutting_ = false;
      const ImVec2 cut_end = io.MousePos;
      const auto find_node = [&](u32 id) -> const Shown * {
        const auto it = std::ranges::find(shown_, id, &Shown::id);
        return it != shown_.end() ? &*it : nullptr;
      };
      for (const ShownLink &link : shown_links_) {
        const Shown *src = find_node(link.source);
        const Shown *dst = find_node(link.target);
        if (!src || !dst) {
          continue;
        }
        const f32 src_y =
            src->is_state ? src->size.y * 0.5f : NodeMetrics::kTitle + NodeMetrics::kRow * 0.5f;
        const f32 dst_y =
            dst->is_state
                ? dst->size.y * 0.5f
                : NodeMetrics::kTitle + (static_cast<f32>(link.input) + 0.5f) * NodeMetrics::kRow;
        const ImVec2 p0 = ToScreen(src->position + glm::vec2(src->size.x, src_y));
        const ImVec2 p1 = ToScreen(dst->position + glm::vec2(0.0f, dst_y));
        if (SegmentsIntersect(cut_start_, cut_end, p0, p1)) {
          events.cut_links.push_back(link.id);
        }
      }
    }
  } else if (hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
             io.MouseDragMaxDistanceSqr[ImGuiMouseButton_Right] < io.MouseDragThreshold * 4.0f) {
    events.menu = pointer_;
  }

  // ImNodes moves the nodes itself while they are dragged; the caller hears of it at the end.
  if (ImGui::IsMouseDown(ImGuiMouseButton_Left) || dragging_) {
    std::vector<std::pair<u32, glm::vec2>> moved;
    for (const Shown &node : shown_) {
      if (std::ranges::find(nodes_, node.id) == nodes_.end()) {
        continue;
      }
      const ImVec2 now = ImNodes::GetNodeGridSpacePos(static_cast<int>(node.id));
      const glm::vec2 position(now.x / scale_, now.y / scale_);
      if (std::abs(position.x - node.position.x) + std::abs(position.y - node.position.y) > 0.5f) {
        moved.emplace_back(node.id, glm::round(position));
      }
    }
    dragging_ = dragging_ || !moved.empty();
    if (dragging_ && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      dragging_ = false;
      events.moved = std::move(moved);
    }
  }
  // Floating micro-bar anchored above the selected node(s) when idle.
  const bool show_bar =
      !nodes_.empty() && !dragging_ && !cutting_ && !ImGui::IsMouseDown(ImGuiMouseButton_Left);
  const f32 eased = Presence(ImGui::GetID("##ng_microbar"), show_bar);
  if (eased > 0.0f) {
    const Shown *anchor = nullptr;
    for (const Shown &node : shown_) {
      if (std::ranges::find(nodes_, node.id) != nodes_.end()) {
        if (anchor == nullptr || node.position.y < anchor->position.y) {
          anchor = &node;
        }
      }
    }
    if (anchor != nullptr) {
      bar_node_ = anchor->id;
    } else if (const auto it = std::ranges::find(shown_, bar_node_, &Shown::id);
               it != shown_.end()) {
      anchor = &*it; // nothing is selected any more, and the bar leaves
    }
    if (anchor != nullptr) {
      const f32 slide_y = std::round((1.0f - eased) * 6.0f * ui_scale_);
      const ImVec2 node_min = ToScreen(anchor->position);
      const f32 btn_s = std::round(22.0f * ui_scale_);
      const f32 gap = std::round(3.0f * ui_scale_);
      const f32 bar_w = btn_s * 3.0f + gap * 4.0f;
      const f32 bar_h = btn_s + gap * 2.0f;
      const ImVec2 bar_min(
          std::clamp(std::round(node_min.x + (anchor->size.x * scale_ - bar_w) * 0.5f),
                     min_.x + 4.0f, std::max(min_.x + 4.0f, max_.x - bar_w - 4.0f)),
          std::clamp(std::round(node_min.y - bar_h - 6.0f * ui_scale_) + slide_y, min_.y + 4.0f,
                     std::max(min_.y + 4.0f, max_.y - bar_h - 4.0f)));
      const ImVec2 bar_max(bar_min.x + bar_w, bar_min.y + bar_h);
      ImDrawList &fg = *ImGui::GetForegroundDrawList();
      fg.PushClipRect(min_, max_, true);
      const f32 rad = theme_->geometry.control_rounding_px * ui_scale_;
      fg.AddRectFilled(bar_min, bar_max, MultiplyAlpha(ImGui::GetColorU32(ImGuiCol_PopupBg), eased),
                       rad);
      fg.AddRect(bar_min, bar_max, Color(theme_->glass_overlays.border, eased), rad, 1.0f);
      struct MicroBtn {
        const char *icon;
        const char *tip;
        int action;
      };
      constexpr std::array<MicroBtn, 3> kBtns{{{
                                                   ICON_LC_MAXIMIZE_2,
                                                   "Frame selection (F)",
                                                   0,
                                               },
                                               {
                                                   ICON_LC_COPY,
                                                   "Duplicate (Ctrl+D)",
                                                   1,
                                               },
                                               {
                                                   ICON_LC_TRASH_2,
                                                   "Delete",
                                                   2,
                                               }}};
      for (size_t i = 0u; i < kBtns.size(); ++i) {
        const ImVec2 bmin(bar_min.x + gap + static_cast<f32>(i) * (btn_s + gap), bar_min.y + gap);
        const ImVec2 bmax(bmin.x + btn_s, bmin.y + btn_s);
        const bool over = ImGui::IsMousePosValid() && io.MousePos.x >= bmin.x &&
                          io.MousePos.x <= bmax.x && io.MousePos.y >= bmin.y &&
                          io.MousePos.y <= bmax.y;
        const f32 hover_t =
            AnimFloat(ImGui::GetID("##ng_mb") ^ static_cast<ImGuiID>(0x9e3779b9u * (i + 1u)),
                      over ? 1.0f : 0.0f, kHoverSpeed);
        if (hover_t > 0.01f) {
          const ImU32 hover_col = kBtns[i].action == 2
                                      ? Color(theme_->colors.danger, 0.28f * hover_t * eased)
                                      : Color(theme_->colors.accent, 0.25f * hover_t * eased);
          fg.AddRectFilled(bmin, bmax, hover_col, rad * 0.7f);
        }
        if (over && show_bar) {
          tooltip_ = kBtns[i].tip;
          if (show_bar && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            if (kBtns[i].action == 0) {
              frame_ = Framing::Glide;
            } else if (kBtns[i].action == 1) {
              events.duplicate_requested = true;
            } else if (kBtns[i].action == 2) {
              events.delete_requested = true;
            }
          }
        }
        const ImVec2 ts = ImGui::CalcTextSize(kBtns[i].icon);
        const glm::vec4 target_ink =
            kBtns[i].action == 2 ? theme_->colors.danger : theme_->colors.text_primary;
        ImVec4 ic_vec = LerpColor(theme_->colors.text_muted, target_ink, hover_t);
        ic_vec.w *= eased;
        fg.AddText({std::floor(bmin.x + (btn_s - ts.x) * 0.5f),
                    std::floor(bmin.y + (btn_s - ts.y) * 0.5f)},
                   ImGui::ColorConvertFloat4ToU32(ic_vec), kBtns[i].icon);
      }
      fg.PopClipRect();
    }
  }

  if (hovered && io.MouseWheel != 0.0f && !dragging_) {
    zoom_to_ =
        std::clamp(zoom_to_ * std::pow(kZoomStep, io.MouseWheel), kSmallestZoom, kLargestZoom);
    anchor_ = {io.MousePos.x - min_.x, io.MousePos.y - min_.y};
    center_to_.reset();
  }
  if (std::abs(zoom_to_ - 1.0f) > 0.005f) {
    const std::string percent = std::format("{:.0f}%", zoom_to_ * 100.0f);
    ImGui::GetWindowDrawList()->AddText(
        {min_.x + 8.0f * ui_scale_, max_.y - ImGui::GetFontSize() - 6.0f * ui_scale_},
        Color(theme_->colors.text_muted), percent.c_str());
  }
  if (const Framing how = std::exchange(frame_, Framing::None); how != Framing::None) {
    MoveView(how);
  }
  if (!tooltip_.empty()) {
    ImGui::SetTooltip("%s", tooltip_.c_str());
  }
  theme_ = nullptr;
  return events;
}

} // namespace mosaic::editor
