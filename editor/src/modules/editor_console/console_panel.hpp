#pragma once

#include <array>
#include <string>
#include <vector>

#include <mosaic/base/defines.hpp>

#include "modules/editor_core/log_store.hpp"

namespace mosaic {
class App;
} // namespace mosaic

namespace mosaic::editor {

class UiFrame;

/// Dockable runtime log console panel reading from LogStore. Main thread only.
class ConsolePanel {
public:
  explicit ConsolePanel(App &app) noexcept : app_(app) {}

  void Draw(UiFrame &frame);

private:
  [[nodiscard]] bool Passes(const LogEntry &entry) const noexcept;
  void Rebuild(const LogStore &store);

  App &app_;
  std::vector<LogEntry> snapshot_{};
  std::vector<size_t> filtered_{};
  std::array<char, 128> search_{};
  std::string last_search_{};
  u64 seen_revision_ = 0u;
  bool seen_info_ = true;
  bool seen_warn_ = true;
  bool seen_error_ = true;
  bool show_info_ = true;
  bool show_warn_ = true;
  bool show_error_ = true;
  bool auto_scroll_ = true;
  bool has_snapshot_ = false;
};

} // namespace mosaic::editor
