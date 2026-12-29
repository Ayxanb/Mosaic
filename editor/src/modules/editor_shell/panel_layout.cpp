#include "modules/editor_shell/panel_layout.hpp"

#include <algorithm>

namespace mosaic::editor {

namespace {

// Not all standard libraries have the heterogeneous erase of C++23 yet.
template <typename Container> bool Erase(Container &container, std::string_view id) {
  const auto it = container.find(id);
  if (it == container.end())
    return false;
  container.erase(it);
  return true;
}

} // namespace

bool Names(const Workspace &workspace, std::string_view id) {
  const auto has = [id](const std::vector<std::string> &ids) {
    return std::ranges::find(ids, id) != ids.end();
  };
  return has(workspace.center) || has(workspace.right.panels) || has(workspace.bottom.panels);
}

bool PanelLayout::IsShown(const Workspace &workspace, std::string_view id) const {
  if (auto_hide.contains(id))
    return true;
  return Names(workspace, id) ? !hidden.contains(id) : opened.contains(id);
}

void PanelLayout::Toggle(const Workspace &workspace, std::string_view id) {
  if (auto_hide.contains(id) || !IsShown(workspace, id))
    Dock(workspace, id);
  else
    Hide(workspace, id);
}

void PanelLayout::Hide(const Workspace &workspace, std::string_view id) {
  Erase(auto_hide, id);
  Erase(opened, id);
  if (Names(workspace, id))
    hidden.emplace(id);
}

void PanelLayout::AutoHide(std::string_view id, Edge edge) {
  if (id == "viewport")
    return;
  Erase(hidden, id);
  auto_hide.insert_or_assign(std::string(id), edge);
}

void PanelLayout::Dock(const Workspace &workspace, std::string_view id) {
  Erase(auto_hide, id);
  Erase(hidden, id);
  if (!Names(workspace, id))
    opened.emplace(id);
}

} // namespace mosaic::editor
