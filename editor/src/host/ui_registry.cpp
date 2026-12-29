#include "host/ui_registry.hpp"

#include <algorithm>
#include <format>
#include <utility>

namespace mosaic::editor {

namespace {

template <typename Desc>
[[nodiscard]] VoidResult CheckNew(std::span<const Desc> existing, const Desc &desc,
                                  std::string_view kind) {
  if (desc.id.empty())
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, std::format("{} without id", kind)});
  if (!desc.draw) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 std::format("{} '{}' has no draw callback", kind, desc.id)});
  }
  if (std::ranges::find(existing, desc.id, &Desc::id) != existing.end()) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 std::format("{} '{}' already exists", kind, desc.id)});
  }
  return {};
}

} // namespace

VoidResult UiRegistry::AddPanel(PanelDesc desc) {
  MOSAIC_TRY(CheckNew<PanelDesc>(panels_, desc, "panel"));
  panels_.push_back(std::move(desc));
  return {};
}

VoidResult UiRegistry::AddOverlay(OverlayDesc desc) {
  MOSAIC_TRY(CheckNew<OverlayDesc>(overlays_, desc, "overlay"));
  const auto at = std::ranges::upper_bound(overlays_, desc.order, {}, &OverlayDesc::order);
  overlays_.insert(at, std::move(desc));
  return {};
}

void UiRegistry::Update(App &app, f32 delta_seconds) const {
  for (const OverlayDesc &overlay : overlays_) {
    if (overlay.update) {
      overlay.update(app, delta_seconds);
    }
  }
}

bool UiRegistry::RemovePanel(std::string_view id) noexcept {
  return std::erase_if(panels_, [id](const PanelDesc &p) { return p.id == id; }) != 0u;
}

bool UiRegistry::RemoveOverlay(std::string_view id) noexcept {
  return std::erase_if(overlays_, [id](const OverlayDesc &o) { return o.id == id; }) != 0u;
}

const PanelDesc *UiRegistry::FindPanel(std::string_view id) const noexcept {
  const auto it = std::ranges::find(panels_, id, &PanelDesc::id);
  return it != panels_.end() ? &*it : nullptr;
}

} // namespace mosaic::editor
