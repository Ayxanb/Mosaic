#pragma once

#include "modules/editor_core/file_dialogs.hpp"

namespace mosaic::editor {

/// The dialogs of the operating system.
class NativeDialogs final : public FileDialogs {
public:
  [[nodiscard]] Result<std::string> OpenFile(const Filter &filter,
                                             const std::string &directory) override;
  [[nodiscard]] Result<std::string> SaveFile(const Filter &filter, const std::string &directory,
                                             const std::string &name) override;
  [[nodiscard]] Result<std::string> PickDirectory(const std::string &directory) override;
};

} // namespace mosaic::editor
