#pragma once

#include <string>

#include <mosaic/base/error.hpp>

namespace mosaic::editor {

/// The system's dialogs for files and directories. Every call blocks until the user has chosen and
/// returns a UTF-8 path, empty when the user cancelled. Main thread only.
class FileDialogs {
public:
  struct Filter {
    std::string name{};      ///< "Scene"
    std::string extension{}; ///< Without the first dot: "scene.json".
  };

  virtual ~FileDialogs() = default;

  /// `directory` is where the dialog starts; empty leaves it to the system.
  [[nodiscard]] virtual Result<std::string> OpenFile(const Filter &filter,
                                                     const std::string &directory) = 0;
  /// The system asks before an existing file is chosen.
  [[nodiscard]] virtual Result<std::string>
  SaveFile(const Filter &filter, const std::string &directory, const std::string &name) = 0;
  [[nodiscard]] virtual Result<std::string> PickDirectory(const std::string &directory) = 0;
};

} // namespace mosaic::editor
