#pragma once

#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

namespace mosaic {
class App;
} // namespace mosaic

namespace mosaic::editor {

class UiFrame;

/// Where a panel goes in a workspace that does not place it explicitly.
enum class PanelArea : u8 { Sidebar, Center, Right, Bottom };

/// A dockable panel. The shell opens and closes the window around `draw`.
struct PanelDesc {
  std::string id{}; ///< Stable name used by workspace layouts, such as "outliner".
  std::string title{};
  std::string icon{}; ///< UTF-8 glyph of the icon font.
  PanelArea area = PanelArea::Center;
  /// The content runs to the card's edge, without window padding, and without tabs while no other
  /// panel shares its place.
  bool full_bleed = false;
  /// Whether the user may collapse this panel into an edge tab (can be overridden per panel).
  bool collapsible = true;
  std::function<void(UiFrame &)> draw{};
};

/// Something drawn above the panels every frame, which opens its own windows when it has anything
/// to show.
struct OverlayDesc {
  std::string id{};
  i32 order = 0; ///< Lower draws first, below the others.
  std::function<void(UiFrame &)> draw{};
  /// Runs before every frame with the seconds since the last one, also while the window is
  /// minimized and nothing is drawn: for work that goes on unseen, such as a build. May be empty.
  std::function<void(App &, f32)> update{};
};

/// The panels and overlays of the active modules. Main thread only. Do not add or remove entries
/// from a callback.
class UiRegistry {
public:
  /// Fails with InvalidArgument on an empty or used id, or without a draw callback.
  [[nodiscard]] VoidResult AddPanel(PanelDesc desc);
  [[nodiscard]] VoidResult AddOverlay(OverlayDesc desc);
  /// False when there is no such entry.
  bool RemovePanel(std::string_view id) noexcept;
  bool RemoveOverlay(std::string_view id) noexcept;

  /// Runs the update callbacks in the order of Overlays.
  void Update(App &app, f32 delta_seconds) const;

  /// Null when unknown; invalidated by adding or removing panels.
  [[nodiscard]] const PanelDesc *FindPanel(std::string_view id) const noexcept;
  /// In registration order.
  [[nodiscard]] std::span<const PanelDesc> Panels() const noexcept { return panels_; }
  /// By ascending order, then registration.
  [[nodiscard]] std::span<const OverlayDesc> Overlays() const noexcept { return overlays_; }

private:
  std::vector<PanelDesc> panels_{};
  std::vector<OverlayDesc> overlays_{};
};

} // namespace mosaic::editor
