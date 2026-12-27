#include "modules/editor_theme_studio/theme_library.hpp"

#include <algorithm>
#include <filesystem>
#include <format>
#include <span>
#include <system_error>
#include <utility>
#include <vector>

#include <mosaic/assets/assets.hpp>
#include <mosaic/base/json.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/platform/filesystem.hpp>

namespace mosaic::editor {

namespace fs = std::filesystem;

namespace {

constexpr std::string_view kThemes = "themes/";
constexpr std::string_view kExtension = ".json";

[[nodiscard]] std::string Manifest(std::string_view theme_id) {
  // Set and Push cannot fail on what they are called on here.
  JsonValue deps = JsonValue::Array();
  (void)deps.Push(JsonValue("mosaic.editor.base"));
  JsonValue manifest = JsonValue::Object();
  (void)manifest.Set("id", JsonValue(std::string_view(std::format("theme.{}", theme_id))));
  (void)manifest.Set("version", JsonValue("1.0.0"));
  (void)manifest.Set("host_api", JsonValue("^0.2.0"));
  (void)manifest.Set("load_order", JsonValue(20));
  (void)manifest.Set("deps", std::move(deps));
  return manifest.Dump(2) + "\n";
}

[[nodiscard]] std::string Document(const ThemeTokens &tokens) {
  return WriteThemeTokens(tokens).Dump(2) + "\n";
}

[[nodiscard]] VoidResult Write(const std::string &file, const std::string &text) {
  return platform::fs::WriteFileAtomic(file, std::as_bytes(std::span(text)));
}

[[nodiscard]] std::unexpected<Error> Invalid(std::string message) {
  return std::unexpected(Error{ErrorCategory::InvalidArgument, std::move(message)});
}

// A theme that would not load again must not get into a file.
[[nodiscard]] VoidResult Check(const ThemeTokens &tokens) {
  MOSAIC_TRY(ParseThemeTokens(WriteThemeTokens(tokens).View()));
  return {};
}

} // namespace

std::string ThemeIdOf(std::string_view name) {
  std::string id;
  for (const char c : name) {
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
      id += c;
    } else if (c >= 'A' && c <= 'Z') {
      id += static_cast<char>(c + 32);
    } else if (!id.empty() && id.back() != '-') {
      id += '-';
    }
  }
  while (id.ends_with('-')) {
    id.pop_back();
  }
  return id.empty() ? "theme" : id;
}

ThemeLibrary::ThemeLibrary(Assets &content, std::string directory)
    : content_(content), directory_(std::move(directory)) {}

bool ThemeLibrary::IsOwn(std::string_view theme_id) const {
  return !theme_id.empty() &&
         platform::fs::Exists(std::format("{}/{}/pack.json", directory_, theme_id)) &&
         platform::fs::Exists(std::format("{0}/{1}/themes/{1}.json", directory_, theme_id));
}

Result<std::string> ThemeLibrary::Save(const ThemeTokens &tokens, std::string_view theme_id) {
  MOSAIC_TRY(Check(tokens));
  std::string id(theme_id);
  if (id.empty()) {
    const std::string wanted = ThemeIdOf(tokens.name);
    id = wanted;
    for (u32 number = 2u;; ++number) {
      MOSAIC_TRY_ASSIGN(const bool taken, content_.Exists(std::format("themes/{}.json", id)));
      if (!taken && !platform::fs::Exists(std::format("{}/{}", directory_, id))) {
        break;
      }
      id = std::format("{}-{}", wanted, number);
    }
  } else if (!IsOwn(id)) {
    return Invalid(std::format("the theme '{}' was not made here", id));
  }

  const std::string pack = std::format("{}/{}", directory_, id);
  MOSAIC_TRY(platform::fs::CreateDirectories(pack + "/themes"));
  MOSAIC_TRY(Write(std::format("{}/themes/{}.json", pack, id), Document(tokens)));
  if (theme_id.empty()) {
    MOSAIC_TRY(Write(pack + "/pack.json", Manifest(id)));
    MOSAIC_TRY(content_.MountPack(pack));
  }
  return id;
}

VoidResult ThemeLibrary::Export(const ThemeTokens &tokens, std::string_view file) {
  MOSAIC_TRY(Check(tokens));
  const std::string id = ThemeIdOf(tokens.name);
  const auto bytes = [](const std::string &text) {
    return std::span(reinterpret_cast<const u8 *>(text.data()), text.size());
  };
  // The writer of streams replaces the file only when it is complete.
  ZipStreamWriter writer;
  MOSAIC_TRY(writer.Begin(file));
  MOSAIC_TRY(writer.AddBytes("pack.json", bytes(Manifest(id))));
  MOSAIC_TRY(writer.AddBytes(std::format("themes/{}.json", id), bytes(Document(tokens))));
  return writer.Finish();
}

Result<std::string> ThemeLibrary::Add(std::string_view file) {
  std::string first;
  {
    // On its own first, so that a file without themes is not copied.
    Assets trial;
    MOSAIC_TRY(trial.MountPack(file));
    MOSAIC_TRY_ASSIGN(const std::vector<std::string> paths, trial.Enumerate("themes"));
    for (std::string_view path : paths) {
      if (path.starts_with(kThemes) && path.ends_with(kExtension)) {
        path.remove_prefix(kThemes.size());
        path.remove_suffix(kExtension.size());
        if (path.find('/') == std::string_view::npos && first.empty()) {
          first = path;
        }
      }
    }
  }
  if (first.empty()) {
    return Invalid("the file has no themes");
  }

  MOSAIC_TRY(platform::fs::CreateDirectories(directory_));
  const auto source = PathFromUtf8<fs::path>(file);
  const fs::path target = PathFromUtf8<fs::path>(directory_) / source.filename();
  std::error_code error;
  if (!fs::copy_file(source, target, fs::copy_options::none, error)) {
    return std::unexpected(
        Error{ErrorCategory::IoFailure,
              error == std::errc::file_exists
                  ? std::string("a mod with the name of this file is already there")
                  : std::format("the file cannot be copied: {}", error.message())});
  }
  if (const auto mounted = content_.MountPack(PathArg(target).Utf8()); !mounted) {
    fs::remove(target, error);
    return std::unexpected(mounted.error());
  }
  return first;
}

} // namespace mosaic::editor
