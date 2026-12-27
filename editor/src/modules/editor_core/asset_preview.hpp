#pragma once

#include <string>
#include <string_view>

namespace mosaic::editor {

/// Which asset the user wants a closer look at. A panel that shows a path asks here, and whoever
/// draws previews follows, so that neither knows the other. Main thread only.
class AssetPreview {
public:
  /// Virtual path of an asset of the project.
  void Show(std::string_view path) { path_ = path; }
  void Close() noexcept { path_.clear(); }
  /// Empty while nothing is previewed.
  [[nodiscard]] const std::string &Path() const noexcept { return path_; }

private:
  std::string path_{};
};

} // namespace mosaic::editor
