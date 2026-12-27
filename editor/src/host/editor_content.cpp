#include "host/editor_content.hpp"

#include <algorithm>
#include <filesystem>
#include <format>
#include <system_error>
#include <utility>

#include <mosaic/base/path_arg.hpp>
#include <mosaic/platform/process.hpp>

namespace mosaic::editor {

namespace fs = std::filesystem;

namespace {

[[nodiscard]] std::string ToUtf8(const fs::path &path) {
  const std::u8string text = path.generic_u8string();
  return {text.begin(), text.end()};
}

[[nodiscard]] VoidResult MountSet(Assets &assets, const std::vector<std::string> &packs) {
  const std::vector<std::string_view> views(packs.begin(), packs.end());
  MOSAIC_TRY(assets.MountPackSet(views));
  return {};
}

[[nodiscard]] std::vector<std::string> FindMods(std::string_view directory) {
  std::vector<std::string> mods;
  std::error_code error;
  for (fs::directory_iterator it(PathFromUtf8<fs::path>(directory), error), end;
       !error && it != end; it.increment(error)) {
    std::error_code ignored;
    if (it->path().extension() == ".zip" || fs::exists(it->path() / "pack.json", ignored))
      mods.push_back(ToUtf8(it->path()));
  }
  std::ranges::sort(mods);
  return mods;
}

} // namespace

std::string PathNextToExecutable(std::string_view relative) {
  const fs::path executable = PathFromUtf8<fs::path>(platform::GetExecutablePath());
  return ToUtf8(executable.parent_path() / PathFromUtf8<fs::path>(relative));
}

Result<std::vector<std::string>> MountEditorContent(Assets &assets,
                                                    std::string_view mod_directory) {
  std::vector<std::string> packs{PathNextToExecutable("content/engine"),
                                 PathNextToExecutable("content/editor_base")};
  std::vector<std::string> skipped;
  assets.ClearMounts();
  MOSAIC_TRY(MountSet(assets, packs));

  // A set mounts whole or not at all, so each mod is tried on top of those already accepted.
  for (std::string &mod : FindMods(mod_directory)) {
    std::vector<std::string> candidate = packs;
    candidate.push_back(mod);
    Assets trial;
    if (auto mounted = MountSet(trial, candidate); !mounted) {
      skipped.push_back(std::format("{}: {}", mod, mounted.error().message));
      continue;
    }
    packs = std::move(candidate);
  }
  if (packs.size() > 2u) {
    assets.ClearMounts();
    MOSAIC_TRY(MountSet(assets, packs));
  }
  return skipped;
}

} // namespace mosaic::editor
