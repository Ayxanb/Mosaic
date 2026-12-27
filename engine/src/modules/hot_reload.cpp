#include <mosaic/modules/hot_reload.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include <mosaic/app/app.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/core/jobsystem.hpp>
#include <mosaic/platform/shared_library.hpp>

#include "modules_log.hpp"

namespace mosaic {

namespace {
namespace fs = std::filesystem;

bool IsValidShadowTag(std::string_view tag) noexcept {
  if (tag.empty())
    return false;
  u32 segments = 1u;
  size_t seg_len = 0u;
  for (const char c : tag) {
    if (c >= '0' && c <= '9') {
      ++seg_len;
    } else if (c == '-') {
      if (seg_len == 0u)
        return false;
      ++segments;
      seg_len = 0u;
    } else {
      return false;
    }
  }
  if (seg_len == 0u)
    return false;
  /* Accept legacy <seq> and current <timestamp>-<addr>-<seq> shadow tags. */
  return segments == 1u || segments == 3u;
}

std::string Utf8(const fs::path &path) { return std::string(PathArg(path).Utf8()); }

Error CloneErrorToHost(const Error &err) {
  return Error{err.category, std::string(err.message.data(), err.message.size())};
}

u32 SweepDirectoryImpl(const fs::path &dir, const std::string &exclude_path,
                       std::string_view stem_filter = {}) noexcept {
  std::error_code ec;
  if (dir.empty() || !fs::is_directory(dir, ec)) {
    return 0u;
  }

  u32 removed = 0u;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code entry_ec;
    if (!it->is_regular_file(entry_ec) || entry_ec) {
      continue;
    }
    const fs::path candidate = it->path();
    const std::string filename = Utf8(candidate.filename());
    const size_t marker = filename.rfind(".hot.");
    const size_t ext_dot = filename.rfind('.');
    if (marker == std::string::npos || ext_dot == std::string::npos || ext_dot <= marker + 5u ||
        !IsValidShadowTag(
            std::string_view(filename).substr(marker + 5u, ext_dot - (marker + 5u))) ||
        (candidate.extension() != ".so" && candidate.extension() != ".dll" &&
         candidate.extension() != ".dylib" && candidate.extension() != ".pdb")) {
      continue;
    }
    if (!stem_filter.empty() && std::string_view(filename).substr(0u, marker) != stem_filter) {
      continue;
    }
    if (!exclude_path.empty() && Utf8(candidate) == exclude_path) {
      continue;
    }
    std::error_code remove_ec;
    if (fs::remove(candidate, remove_ec) && !remove_ec) {
      ++removed;
    }
  }
  return removed;
}

fs::path PdbBeside(const fs::path &library) { return fs::path(library).replace_extension(".pdb"); }

void RemoveShadow(const std::string &shadow_path) noexcept {
  if (shadow_path.empty())
    return;
  std::error_code ec;
  const auto library = PathFromUtf8<fs::path>(shadow_path);
  fs::remove(library, ec);
  fs::remove(PdbBeside(library), ec);
}

void DrainJobs() noexcept { jobsystem::DetachedCounter().Wait(); }
} /* namespace */

ShadowCopyModuleLoader::ShadowCopyModuleLoader(std::string_view shadow_dir) {
  if (!shadow_dir.empty()) {
    swept_directory_ = std::string(shadow_dir);
    (void)SweepDirectoryImpl(PathFromUtf8<fs::path>(swept_directory_), {});
  }
}

ShadowCopyModuleLoader::~ShadowCopyModuleLoader() noexcept { Unload(nullptr); }

u32 ShadowCopyModuleLoader::SweepOrphanedShadows(std::string_view directory) noexcept {
  return SweepDirectoryImpl(PathFromUtf8<fs::path>(directory), {});
}

Result<ShadowCopyModuleLoader::Image>
ShadowCopyModuleLoader::OpenImage(std::string_view source_library_path) {
  std::error_code ec;
  const auto src = PathFromUtf8<fs::path>(source_library_path);
  if (!fs::is_regular_file(src, ec)) {
    return std::unexpected(Error{ErrorCategory::IoFailure, "Hot-reload source library not found"});
  }

  const fs::path shadow_dir = src.parent_path();
  const std::string src_stem = Utf8(src.stem());
  const std::string shadow_dir_str = Utf8(shadow_dir);
  const std::string sweep_key = shadow_dir_str + "\n" + src_stem;
  if (swept_directory_ != shadow_dir_str && swept_directory_ != sweep_key) {
    /* Only sweep shadow files matching this library's stem so concurrent
       loaders sharing a directory never unlink each other's active shadows. */
    (void)SweepDirectoryImpl(shadow_dir, shadow_path_, src_stem);
    swept_directory_ = sweep_key;
  }

  const auto nonce = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                     "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this));
  const fs::path dst = shadow_dir / PathFromUtf8<fs::path>(src_stem + ".hot." + nonce + "-" +
                                                           std::to_string(reload_count_ + 1u) +
                                                           Utf8(src.extension()));
  fs::copy_file(src, dst, fs::copy_options::none, ec);
  if (ec) {
    fs::remove(dst, ec); /* a copy that failed halfway */
    return std::unexpected(
        Error{ErrorCategory::IoFailure, "Failed to shadow-copy hot-reload library"});
  }
  if (const fs::path pdb = PdbBeside(src); fs::is_regular_file(pdb, ec)) {
    fs::copy_file(pdb, PdbBeside(dst), fs::copy_options::none, ec);
    if (ec)
      LOG_WARN(logcat::LogModules, "Could not shadow-copy '{}': {}", Utf8(pdb), ec.message());
  }

  Image image{.handle = platform::LoadSharedLibrary(dst), .shadow_path = Utf8(dst)};
  const auto reject = [&image](Error error) {
    Close(image);
    return std::unexpected(std::move(error));
  };
  if (!image.handle)
    return reject(Error{ErrorCategory::IoFailure, "Failed to load shadow-copied library"});
  auto *query = reinterpret_cast<HotReloadQueryFn>(
      platform::GetSymbol(image.handle, "mosaic_hot_reload_query"));
  if (!query) {
    return reject(
        Error{ErrorCategory::InvalidArgument, "Missing mosaic_hot_reload_query entry point"});
  }
  image.entry = query();
  if (auto abi = VerifyToolchainAbi(image.entry.abi_hash); !abi)
    return reject(std::move(abi.error()));
  if (!image.entry.get_revision) {
    return reject(Error{ErrorCategory::InvalidArgument, "Hot-reload entry missing get_revision"});
  }
  return image;
}

void ShadowCopyModuleLoader::Close(Image &image) noexcept {
  if (image.handle)
    platform::UnloadSharedLibrary(image.handle);
  image.handle = nullptr;
  RemoveShadow(image.shadow_path);
}

/* Runs on_load and after_reload. On failure nothing in the host points into
   `image` any more. */
VoidResult ShadowCopyModuleLoader::Start(Image &image, App *app, std::string_view state) {
  if (!app)
    return {};
  bool on_load_ok = false;
  VoidResult result{};
  if (image.entry.on_load) {
    const ModuleScope scope(hooks_.module_id);
    result = image.entry.on_load(*app, state);
  }
  if (result) {
    on_load_ok = true;
    if (hooks_.after_reload)
      result = hooks_.after_reload(*app);
  }
  if (result)
    return result;

  /* Copy the error into host-owned storage and destroy the module-returned
     Error while `image` is still mapped. */
  Error host_error = CloneErrorToHost(result.error());
  result = {};

  DrainJobs();
  if (on_load_ok) {
    const auto released = Stop(*app);
    if (hooks_.before_unload)
      hooks_.before_unload(*app, image.handle);
    if (!released) {
      LOG_WARN(logcat::LogModules,
               "Module on_unload failed after a failed load; it stays mapped: {}",
               released.error().message);
      image.handle = nullptr;
    }
  } else if (hooks_.before_unload) {
    hooks_.before_unload(*app, image.handle);
  }
  return std::unexpected(std::move(host_error));
}

/* on_unload of whichever image on_load last ran for: Start() makes the image it
   is starting current while it runs. */
Result<std::string> ShadowCopyModuleLoader::Stop(App &app) {
  if (!current_entry_.on_unload)
    return std::string{};
  const ModuleScope scope(hooks_.module_id);
  auto state = current_entry_.on_unload(app);
  DrainJobs();
  return state;
}

void ShadowCopyModuleLoader::Adopt(Image image) noexcept {
  handle_ = image.handle;
  shadow_path_ = std::move(image.shadow_path);
  current_entry_ = image.entry;
  current_revision_ = handle_ ? current_entry_.get_revision() : 0u;
}

VoidResult ShadowCopyModuleLoader::LoadOrReload(std::string_view source_library_path, App *app) {
  const auto tag = reinterpret_cast<std::uintptr_t>(app);
  if (handle_ && tag != host_tag_)
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "Reload host changed"});
  const bool hooked = hooks_.begin || hooks_.check_unload || hooks_.before_unload ||
                      hooks_.after_reload || hooks_.end;
  if (!app && hooked) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "A loader with reload hooks needs an App"});
  }

  auto opened = OpenImage(source_library_path);
  if (!opened)
    return std::unexpected(std::move(opened.error()));
  Image next = std::move(*opened);

  DrainJobs();
  if (app && hooks_.begin)
    hooks_.begin(*app);
  const auto finish = [&](VoidResult result) {
    if (app && hooks_.end)
      hooks_.end(*app);
    return result;
  };

  Image old{.handle = handle_, .shadow_path = shadow_path_, .entry = current_entry_};
  std::string state;
  if (old.handle && app) {
    if (hooks_.check_unload) {
      if (auto allowed = hooks_.check_unload(*app, old.handle); !allowed) {
        Close(next);
        return finish(std::move(allowed));
      }
    }
    auto released = Stop(*app);
    if (!released) {
      Error stop_error = CloneErrorToHost(released.error());
      released = {};
      Close(next);
      return finish(std::unexpected(std::move(stop_error)));
    }
    state = std::move(*released);
    if (hooks_.before_unload)
      hooks_.before_unload(*app, old.handle);
  }

  current_entry_ = next.entry;
  if (auto started = Start(next, app, state); !started) {
    Error start_error = CloneErrorToHost(started.error());
    started = {};
    current_entry_ = old.entry;
    Close(next);
    if (old.handle && app) {
      if (auto restored = Start(old, app, state); !restored) {
        LOG_ERROR(logcat::LogModules,
                  "Rollback to the previous build failed: {}; no module is loaded",
                  restored.error().message);
        restored = {};
        Close(old);
        Adopt({});
        host_tag_ = 0;
      } else {
        LOG_WARN(logcat::LogModules, "Reload failed; the previous build is running again");
      }
    }
    return finish(std::unexpected(std::move(start_error)));
  }

  ++reload_count_;
  host_tag_ = tag;
  Adopt(std::move(next));
  Close(old);
  LOG_INFO(logcat::LogModules, "{} '{}' (revision {}, load #{})",
           reload_count_ == 1u ? "Loaded" : "Hot-reloaded",
           Utf8(PathFromUtf8<fs::path>(source_library_path).filename()), current_revision_,
           reload_count_);
  return finish({});
}

void ShadowCopyModuleLoader::Unload(App *app) noexcept {
  if (!handle_)
    return;
  Image old{.handle = handle_, .shadow_path = shadow_path_, .entry = current_entry_};
  const bool host_given = app && reinterpret_cast<std::uintptr_t>(app) == host_tag_;
  if (host_tag_ != 0 && !host_given) {
    LOG_WARN(logcat::LogModules, "Module '{}' released without its App; the library stays mapped",
             old.shadow_path);
  } else {
    DrainJobs();
    if (host_given) {
      if (hooks_.begin)
        hooks_.begin(*app);
      const auto released = Stop(*app);
      if (hooks_.before_unload)
        hooks_.before_unload(*app, old.handle);
      if (!released) {
        LOG_WARN(logcat::LogModules, "Module on_unload failed; it stays mapped: {}",
                 released.error().message);
        old.handle = nullptr;
      }
      if (hooks_.end)
        hooks_.end(*app);
    }
    Close(old);
  }
  host_tag_ = 0;
  Adopt({});
}

} /* namespace mosaic */
