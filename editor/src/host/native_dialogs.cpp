#include "host/native_dialogs.hpp"

#include <filesystem>

#include <nfd.h>

#include <mosaic/base/path_arg.hpp>

namespace mosaic::editor {

namespace {

struct Session {
  bool ready = NFD_Init() == NFD_OKAY;

  Session() = default;
  ~Session() {
    if (ready)
      NFD_Quit();
  }
  Session(const Session &) = delete;
  Session &operator=(const Session &) = delete;
};

// `show` runs one dialog, which on success hands over a path to free.
template <typename Show> [[nodiscard]] Result<std::string> Run(Show show) {
  const Session session;
  if (!session.ready) {
    return std::unexpected(Error{ErrorCategory::DeviceFailure, "the system has no file dialogs"});
  }
  nfdu8char_t *path = nullptr;
  switch (show(&path)) {
  case NFD_OKAY: {
    std::string chosen(path);
    NFD_FreePathU8(path);
    return chosen;
  }
  case NFD_CANCEL:
    return std::string();
  case NFD_ERROR:
    break;
  }
  const char *reason = NFD_GetError();
  return std::unexpected(
      Error{ErrorCategory::DeviceFailure, reason != nullptr ? reason : "the file dialog failed"});
}

// In the system's own spelling, the only one its dialogs take.
[[nodiscard]] std::string Native(const std::string &directory) {
  auto path = PathFromUtf8<std::filesystem::path>(directory);
  path.make_preferred();
  const auto text = path.u8string();
  return std::string(text.begin(), text.end());
}

} // namespace

Result<std::string> NativeDialogs::OpenFile(const Filter &filter, const std::string &directory) {
  const nfdu8filteritem_t item{filter.name.c_str(), filter.extension.c_str()};
  const bool has_filter = !filter.extension.empty();
  const std::string start = Native(directory);
  return Run([&](nfdu8char_t **path) {
    return NFD_OpenDialogU8(path, has_filter ? &item : nullptr, has_filter ? 1 : 0,
                            start.empty() ? nullptr : start.c_str());
  });
}

Result<std::string> NativeDialogs::SaveFile(const Filter &filter, const std::string &directory,
                                            const std::string &name) {
  const nfdu8filteritem_t item{filter.name.c_str(), filter.extension.c_str()};
  const std::string start = Native(directory);
  return Run([&](nfdu8char_t **path) {
    return NFD_SaveDialogU8(path, &item, 1, start.empty() ? nullptr : start.c_str(), name.c_str());
  });
}

Result<std::string> NativeDialogs::PickDirectory(const std::string &directory) {
  const std::string start = Native(directory);
  return Run([&](nfdu8char_t **path) {
    return NFD_PickFolderU8(path, start.empty() ? nullptr : start.c_str());
  });
}

} // namespace mosaic::editor
