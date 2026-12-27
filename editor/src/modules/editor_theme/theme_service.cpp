#include "modules/editor_theme/theme_service.hpp"

#include <algorithm>
#include <atomic>
#include <format>
#include <tuple>
#include <utility>

#include <mosaic/assets/assets.hpp>
#include <mosaic/base/check.hpp>
#include <mosaic/platform/file_watcher.hpp>

namespace mosaic::editor {

namespace {

// Seconds without another file event before the theme is read, so that a file is not read while an
// editor is still writing it.
constexpr f32 kSettleSeconds = 0.1f;

constexpr std::string_view kDirectory = "themes/";
constexpr std::string_view kExtension = ".json";

[[nodiscard]] Result<ThemeTokens> Load(const Assets &assets, std::string_view id) {
  const std::string path = std::format("{}{}{}", kDirectory, id, kExtension);
  MOSAIC_TRY_ASSIGN(const PatchedJsonResult document, assets.ResolvePatchedJson(path));
  Result<ThemeTokens> tokens = ParseThemeTokens(document.value.View());
  if (!tokens)
    return std::unexpected(std::move(tokens).error().WithContext(path));
  return tokens;
}

} // namespace

struct ThemeService::Impl {
  const Assets &assets;
  std::string id{};
  ThemeTokens loaded{}; // the theme file or the preview, without the gradient override
  std::optional<ThemeGradient> gradient_override{};
  ThemeTokens from{};
  ThemeTokens target{};
  ThemeTokens current{};
  f32 elapsed = kTransitionSeconds;
  f32 reload_in = 0.0f; // seconds; positive while a file change settles
  std::string last_error{};
  std::atomic<bool> files_changed{false};
  // Declared last: a watcher's thread writes files_changed until the watcher is destroyed.
  std::vector<std::unique_ptr<platform::FileWatcher>> watchers{};

  void Retarget() {
    ThemeTokens next = loaded;
    if (gradient_override)
      next.backdrop.gradient = *gradient_override;
    if (next == target)
      return;
    target = std::move(next);
    from = current;
    elapsed = 0.0f;
  }
};

ThemeService::ThemeService(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}

ThemeService::~ThemeService() = default;

Result<std::unique_ptr<ThemeService>> ThemeService::Create(const Assets &assets,
                                                           std::string_view theme_id) {
  MOSAIC_TRY_ASSIGN(ThemeTokens tokens, Load(assets, theme_id));
  auto impl = std::make_unique<Impl>(assets);
  impl->id = theme_id;
  impl->loaded = tokens;
  impl->from = tokens;
  impl->target = tokens;
  impl->current = std::move(tokens);
  return std::unique_ptr<ThemeService>(new ThemeService(std::move(impl)));
}

const ThemeTokens &ThemeService::Current() const noexcept { return impl_->current; }

const ThemeTokens &ThemeService::Target() const noexcept { return impl_->target; }

const ThemeTokens &ThemeService::Loaded() const noexcept { return impl_->loaded; }

const std::string &ThemeService::ActiveId() const noexcept { return impl_->id; }

std::vector<ThemeEntry> ThemeService::Available() const {
  std::vector<ThemeEntry> entries;
  const auto paths = impl_->assets.Enumerate("themes");
  if (!paths)
    return entries;
  for (const std::string &path : *paths) {
    std::string_view id = path;
    if (!id.starts_with(kDirectory) || !id.ends_with(kExtension))
      continue;
    id.remove_prefix(kDirectory.size());
    id.remove_suffix(kExtension.size());
    if (id.find('/') != std::string_view::npos)
      continue;
    // A theme that does not load cannot be chosen, so it is not offered.
    if (const auto tokens = Load(impl_->assets, id))
      entries.push_back({std::string(id), tokens->name});
  }
  std::ranges::sort(entries, [](const ThemeEntry &a, const ThemeEntry &b) {
    return std::tie(a.name, a.id) < std::tie(b.name, b.id);
  });
  return entries;
}

VoidResult ThemeService::SetTheme(std::string_view theme_id) {
  MOSAIC_TRY_ASSIGN(ThemeTokens tokens, Load(impl_->assets, theme_id));
  impl_->id = theme_id;
  impl_->loaded = std::move(tokens);
  impl_->last_error.clear();
  impl_->Retarget();
  return {};
}

void ThemeService::SetGradientOverride(std::optional<ThemeGradient> gradient) {
  MOSAIC_ASSERT(!gradient || gradient->count == 2u || gradient->count == 3u,
                "a gradient has two or three stops");
  impl_->gradient_override = gradient;
  impl_->Retarget();
}

void ThemeService::SetPreview(const ThemeTokens &tokens) {
  impl_->loaded = tokens;
  impl_->Retarget();
}

VoidResult ThemeService::WatchDirectory(std::string_view directory) {
  auto watcher = platform::FileWatcher::Create(
      PathArg(directory),
      [changed = &impl_->files_changed](std::vector<std::string>) { changed->store(true); });
  if (!watcher) {
    return std::unexpected(Error{ErrorCategory::IoFailure,
                                 std::format("cannot watch the theme directory {}", directory)});
  }
  impl_->watchers.push_back(std::move(watcher));
  return {};
}

VoidResult ThemeService::Reload() {
  Result<ThemeTokens> tokens = Load(impl_->assets, impl_->id);
  if (!tokens) {
    impl_->last_error = tokens.error().message;
    return std::unexpected(std::move(tokens).error());
  }
  impl_->loaded = *std::move(tokens);
  impl_->last_error.clear();
  impl_->Retarget();
  return {};
}

const std::string &ThemeService::LastError() const noexcept { return impl_->last_error; }

bool ThemeService::Update(f32 delta_seconds) {
  Impl &impl = *impl_;
  if (impl.files_changed.exchange(false)) {
    impl.reload_in = kSettleSeconds;
  } else if (impl.reload_in > 0.0f) {
    impl.reload_in -= delta_seconds;
    if (impl.reload_in <= 0.0f)
      (void)Reload(); // the failure is kept in LastError()
  }

  if (impl.elapsed >= kTransitionSeconds)
    return false;
  impl.elapsed += std::max(delta_seconds, 0.0f);
  ThemeTokens next = LerpThemeTokens(impl.from, impl.target, impl.elapsed / kTransitionSeconds);
  const bool changed = next != impl.current;
  impl.current = std::move(next);
  return changed;
}

} // namespace mosaic::editor
