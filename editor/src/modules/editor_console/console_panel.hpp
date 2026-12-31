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

/// Dockable runtime log console panel reading from LogStore. Main thread only.
class ConsolePanel {
public:
  explicit ConsolePanel(App &app) noexcept : app_(app) {}

  enum Kind : size_t { kInfo, kWarning, kError, kKinds };

  void Draw();

private:
  void Rebuild(const LogStore &store);

  App &app_;
  std::vector<LogEntry> snapshot_{};
  std::vector<size_t> filtered_{};
  std::array<char, 128> search_{};
  std::array<bool, kKinds> show_{true, true, true};
  // What filtered_ was made from.
  u64 seen_revision_ = ~0ull;
  std::array<bool, kKinds> seen_show_{};
  std::string seen_search_{};
  bool auto_scroll_ = true;
};

} // namespace mosaic::editor
