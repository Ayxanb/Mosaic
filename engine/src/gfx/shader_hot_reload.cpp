#include <mosaic/gfx/shader_hot_reload.hpp>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <utility>
#include <vector>

#include <mosaic/gfx/pass.hpp>
#include <mosaic/platform/filesystem.hpp>
#include <mosaic/platform/process.hpp>

#include "gfx_log.hpp"

namespace mosaic::gfx {

namespace detail {
struct ShaderSubscribers {
  struct Entry {
    u64 id = 0u;
    std::string filename;
    rhi::ShaderStage stage = rhi::ShaderStage::Vertex;
    ShaderReloadCallback on_reload;
  };
  std::vector<Entry> entries;
  u64 next_id = 1u;

  [[nodiscard]] bool Has(std::string_view filename) const {
    return std::ranges::find(entries, filename, &Entry::filename) != entries.end();
  }
};
} /* namespace detail */

namespace {

/* Relative filenames resolve against the watched directory; absolute ones pass through. */
[[nodiscard]] std::filesystem::path ResolveShaderPath(std::string_view shader_dir_utf8,
                                                      const std::string &filename) {
  const auto file_path = PathFromUtf8<std::filesystem::path>(filename);
  if (shader_dir_utf8.empty() || file_path.is_absolute()) {
    return file_path;
  }
  return PathFromUtf8<std::filesystem::path>(shader_dir_utf8) / file_path;
}

#if defined(MOSAIC_HAS_FILE_WATCHER)
[[nodiscard]] const char *StageName(rhi::ShaderStage stage) noexcept {
  switch (stage) {
  case rhi::ShaderStage::Vertex:
    return "vertex";
  case rhi::ShaderStage::Fragment:
    return "fragment";
  case rhi::ShaderStage::Compute:
    return "compute";
  case rhi::ShaderStage::Hull:
    return "hull";
  case rhi::ShaderStage::Domain:
    return "domain";
  }
  return "";
}

/* Runs mosaic-cook for one rule without a shell. The error carries the compiler output. */
[[nodiscard]] VoidResult Cook(const ShaderRecompileConfig &cfg, const ShaderSourceRule &rule) {
  const std::string output =
      cfg.output_dir + "/" + rule.name + "." + StageName(rule.stage) + ".spv";
  std::vector<std::string> args = {"cook-shader",
                                   cfg.source_dir + "/" + rule.source,
                                   output,
                                   "--target",
                                   "spirv",
                                   "--stage",
                                   StageName(rule.stage),
                                   "--entry",
                                   rule.entry,
                                   "--debug",
                                   "--reflect",
                                   output + ".json"};
  if (!cfg.slangc.empty()) {
    args.insert(args.end(), {"--slangc", cfg.slangc});
  }
  for (const std::string &dir : cfg.include_dirs) {
    args.insert(args.end(), {"--include", dir});
  }
  auto proc = platform::Process::Start({
      .program = cfg.cook,
      .args = std::move(args),
      .capture_output = true,
  });
  if (!proc) {
    return std::unexpected(proc.error());
  }
  const i32 status = proc->Wait();
  const std::string output_text = proc->ReadOutput();
  if (status != 0) {
    return std::unexpected(Error{ErrorCategory::ParseFailure, "Compiling " + rule.source + " (" +
                                                                  StageName(rule.stage) +
                                                                  ") failed: " + output_text});
  }
  return {};
}
#else
[[nodiscard]] Error Disabled() {
  return Error{ErrorCategory::UnsupportedFormat,
               "Shader hot reload is disabled (MOSAIC_ENABLE_FILE_WATCHER=OFF)"};
}
#endif

} /* namespace */

ShaderSubscription &ShaderSubscription::operator=(ShaderSubscription &&other) noexcept {
  if (this != &other) {
    Reset();
    list_ = std::move(other.list_);
    id_ = other.id_;
  }
  return *this;
}

void ShaderSubscription::Reset() noexcept {
  if (const auto list = list_.lock()) {
    std::erase_if(list->entries, [this](const auto &entry) { return entry.id == id_; });
  }
  list_.reset();
}

ShaderHotReloader::ShaderHotReloader()
    : subscribers_(std::make_shared<detail::ShaderSubscribers>()) {}

ShaderHotReloader::~ShaderHotReloader() { StopWatchers(); }

void ShaderHotReloader::StopWatchers() noexcept {
  for (auto *watcher : {&watcher_, &source_watcher_}) {
    if (*watcher) {
      (*watcher)->Stop();
      watcher->reset();
    }
  }
}

VoidResult ShaderHotReloader::WatchDirectory(PathArg shader_dir) {
#if defined(MOSAIC_HAS_FILE_WATCHER)
  if (shader_dir.Empty() || !platform::fs::IsDirectory(shader_dir)) {
    return std::unexpected(
        Error{ErrorCategory::FileNotFound,
              "Shader directory '" + std::string(shader_dir.Utf8()) + "' does not exist"});
  }

  if (watcher_) {
    watcher_->Stop();
  }
  {
    std::scoped_lock lock(pending_mutex_);
    raw_changed_names_.clear();
  }
  debounced_pending_.clear();

  watcher_ = platform::FileWatcher::Create(shader_dir, [this](std::vector<std::string> names) {
    std::scoped_lock lock(pending_mutex_);
    raw_changed_names_.insert(raw_changed_names_.end(), names.begin(), names.end());
  });
  if (!watcher_) {
    return std::unexpected(
        Error{ErrorCategory::IoFailure,
              "Watching shader directory '" + std::string(shader_dir.Utf8()) + "' failed"});
  }
  shader_dir_utf8_ = std::string(shader_dir.Utf8());
  LOG_INFO(logcat::LogRender, "Watching '{}' for shader changes", shader_dir_utf8_);
  return {};
#else
  (void)shader_dir;
  return std::unexpected(Disabled());
#endif
}

VoidResult ShaderHotReloader::WatchSources(ShaderRecompileConfig config) {
#if defined(MOSAIC_HAS_FILE_WATCHER)
  source_watcher_ =
      platform::FileWatcher::Create(config.source_dir, [this](std::vector<std::string> names) {
        std::scoped_lock lock(pending_mutex_);
        raw_source_names_.insert(raw_source_names_.end(), names.begin(), names.end());
      });
  if (!source_watcher_) {
    return std::unexpected(Error{ErrorCategory::IoFailure, "Watching shader source directory '" +
                                                               config.source_dir + "' failed"});
  }
  recompile_ = std::move(config);
  return {};
#else
  recompile_ = std::move(config);
  return std::unexpected(Disabled());
#endif
}

VoidResult ShaderHotReloader::Recompile(std::string_view source_file) {
#if defined(MOSAIC_HAS_FILE_WATCHER)
  const bool named = std::ranges::find(recompile_.rules, source_file, &ShaderSourceRule::source) !=
                     recompile_.rules.end();
  VoidResult result{};
  for (const ShaderSourceRule &rule : recompile_.rules) {
    if (named && rule.source != source_file) {
      continue;
    }
    if (auto cooked = Cook(recompile_, rule); !cooked && result) {
      result = std::move(cooked);
    }
  }
  return result;
#else
  (void)source_file;
  return std::unexpected(Disabled());
#endif
}

ShaderSubscription ShaderHotReloader::Subscribe(std::string filename, rhi::ShaderStage stage,
                                                ShaderReloadCallback on_reload) {
  ShaderSubscription token;
  token.list_ = subscribers_;
  token.id_ = subscribers_->next_id++;
  subscribers_->entries.push_back({token.id_, std::move(filename), stage, std::move(on_reload)});
  return token;
}

u32 ShaderHotReloader::PollAndReload(rhi::RhiDevice &device, f32 dt_seconds) {
  std::vector<std::string> incoming;
  std::vector<std::string> sources;
  {
    std::scoped_lock lock(pending_mutex_);
    incoming.swap(raw_changed_names_);
    sources.swap(raw_source_names_);
  }
  const f32 clamped_dt = dt_seconds > 0.0f ? dt_seconds : 0.0f;

  for (auto &name : sources) {
    if (name.ends_with(".slang") || name == "*") {
      source_delay_ = debounce_seconds_;
      if (std::ranges::find(pending_sources_, name) == pending_sources_.end()) {
        pending_sources_.push_back(std::move(name));
      }
    }
  }
  if (!pending_sources_.empty() && (source_delay_ -= clamped_dt) <= 0.0f) {
    for (const std::string &name : std::exchange(pending_sources_, {})) {
      if (auto cooked = Recompile(name); !cooked) {
        LOG_ERROR(logcat::LogRender, "{}; keeping the previous shader", cooked.error().message);
      }
    }
  }

  for (const auto &raw_name : incoming) {
    if (raw_name == "*") {
      for (const auto &entry : subscribers_->entries) {
        debounced_pending_[entry.filename] = debounce_seconds_;
      }
      continue;
    }

    if (subscribers_->Has(raw_name)) {
      debounced_pending_[raw_name] = debounce_seconds_;
      continue;
    }

    const std::string base = std::filesystem::path(raw_name).filename().string();
    if (subscribers_->Has(base)) {
      debounced_pending_[base] = debounce_seconds_;
    }
  }

  std::vector<std::string> ready_files;
  for (auto it = debounced_pending_.begin(); it != debounced_pending_.end();) {
    it->second -= clamped_dt;
    if (it->second <= 0.0f) {
      ready_files.push_back(it->first);
      it = debounced_pending_.erase(it);
    } else {
      ++it;
    }
  }

  u32 reloaded = 0u;
  for (const auto &filename : ready_files) {
    auto res = ReloadFileNow(device, filename);
    if (!res) {
      LOG_ERROR(logcat::LogRender, "Reloading shader '{}' failed: {}; keeping the previous version",
                filename, res.error().message);
    } else if (*res) {
      LOG_INFO(logcat::LogRender, "Reloaded shader '{}'", filename);
      ++reloaded;
    } else {
      LOG_WARN(logcat::LogRender, "Shader '{}' reloaded but no subscriber accepted it", filename);
    }
  }
  return reloaded;
}

Result<bool> ShaderHotReloader::ReloadFileNow(rhi::RhiDevice &device, const std::string &filename) {
  /* Snapshot the ids: callbacks may subscribe and unsubscribe. */
  std::vector<u64> targets;
  for (const auto &entry : subscribers_->entries) {
    if (entry.filename == filename) {
      targets.push_back(entry.id);
    }
  }
  if (targets.empty()) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "Shader '" + filename + "' is not registered for hot reload"});
  }

  std::vector<std::byte> bytes;
  const std::filesystem::path full_path = ResolveShaderPath(shader_dir_utf8_, filename);
  if (auto read_res = platform::fs::ReadFile(full_path, &bytes); !read_res)
    return std::unexpected(read_res.error());

  if (bytes.empty() || (bytes.size() % sizeof(u32)) != 0u) {
    return std::unexpected(
        Error{ErrorCategory::ParseFailure,
              "SPIR-V file '" + filename + "' is empty or not a multiple of 4 bytes"});
  }

  std::vector<u32> words(bytes.size() / sizeof(u32));
  std::memcpy(words.data(), bytes.data(), bytes.size());

  if (words[0] != gfx::kSpirvMagic) {
    return std::unexpected(
        Error{ErrorCategory::ParseFailure, "File '" + filename + "' has no SPIR-V magic header"});
  }

  bool accepted = false;
  for (const u64 id : targets) {
    const auto entry =
        std::ranges::find(subscribers_->entries, id, &detail::ShaderSubscribers::Entry::id);
    if (entry == subscribers_->entries.end()) {
      continue;
    }
    const rhi::ShaderStage stage = entry->stage;
    const ShaderReloadCallback callback = entry->on_reload;

    rhi::ShaderDesc desc{};
    desc.stage = stage;
    desc.bytecode = std::as_bytes(std::span<const u32>{words});
    const auto shader = device.CreateShader(desc);
    if (!shader) {
      return std::unexpected(shader.error().WithContext("Creating shader module"));
    }
    if (callback && callback({.filename = filename,
                              .full_path = full_path.string(),
                              .stage = stage,
                              .new_shader = *shader})) {
      accepted = true;
    } else if (auto destroyed = device.Destroy(*shader); !destroyed) {
      LOG_WARN(logcat::LogRender, "Destroying declined shader module for '{}' failed: {}", filename,
               destroyed.error().message);
    }
  }
  total_reloads_ += accepted ? 1u : 0u;
  return accepted;
}

void ShaderHotReloader::SetDebounceSeconds(f32 seconds) noexcept {
  debounce_seconds_ = seconds > 0.0f ? seconds : 0.0f;
}

u32 ShaderHotReloader::TotalReloads() const noexcept { return total_reloads_; }

void ShaderHotReloader::Clear() noexcept {
  StopWatchers();
  {
    std::scoped_lock lock(pending_mutex_);
    raw_changed_names_.clear();
    raw_source_names_.clear();
  }
  debounced_pending_.clear();
  pending_sources_.clear();
  recompile_ = {};
  subscribers_->entries.clear();
  shader_dir_utf8_.clear();
  total_reloads_ = 0u;
}

} /* namespace mosaic::gfx */
