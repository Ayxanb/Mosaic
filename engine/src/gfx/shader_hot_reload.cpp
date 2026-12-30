#include <mosaic/gfx/shader_hot_reload.hpp>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <utility>
#include <vector>

#include <mosaic/base/json.hpp>
#include <mosaic/gfx/pass.hpp>
#include <mosaic/platform/filesystem.hpp>
#include <mosaic/platform/process.hpp>

#include "gfx_log.hpp"

namespace mosaic::gfx {

namespace detail {
struct ShaderSubscribers {
  struct Entry {
    u64 id = 0u;
    std::string name;
    rhi::ShaderStage stage = rhi::ShaderStage::Vertex;
    ShaderReloadCallback on_reload;
  };
  std::vector<Entry> entries;
  u64 next_id = 1u;

  [[nodiscard]] bool Has(std::string_view name) const {
    return std::ranges::find(entries, name, &Entry::name) != entries.end();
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
/* Runs mosaic-cook for one rule without a shell. The error carries the compiler output. */
[[nodiscard]] VoidResult Cook(const ShaderRecompileConfig &cfg, const ShaderSourceRule &rule) {
  const std::string output =
      cfg.output_dir + "/" + rule.name + "." + ShaderStageName(rule.stage) + ".spv";
  std::vector<std::string> args = {"cook-shader",
                                   cfg.source_dir + "/" + rule.source,
                                   output,
                                   "--target",
                                   "spirv",
                                   "--stage",
                                   ShaderStageName(rule.stage),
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
                                                                  ShaderStageName(rule.stage) +
                                                                  ") failed: " + output_text});
  }
  return {};
}

/* The rules that cooked the shaders of `dir`, read back from their sidecars. */
[[nodiscard]] Result<std::vector<ShaderSourceRule>> RulesFromSidecars(const std::string &dir) {
  constexpr std::string_view kSuffix = ".spv.json";
  constexpr rhi::ShaderStage kStages[] = {rhi::ShaderStage::Vertex, rhi::ShaderStage::Fragment,
                                          rhi::ShaderStage::Compute, rhi::ShaderStage::Hull,
                                          rhi::ShaderStage::Domain};
  std::vector<ShaderSourceRule> rules;
  std::error_code ec;
  for (std::filesystem::directory_iterator it(PathFromUtf8<std::filesystem::path>(dir), ec), end;
       !ec && it != end; it.increment(ec)) {
    const PathArg path(it->path());
    const std::string_view file = path.Utf8().substr(path.Utf8().find_last_of("/\\") + 1u);
    if (!file.ends_with(kSuffix)) {
      continue;
    }
    std::string text;
    MOSAIC_TRY(platform::fs::ReadTextFile(path, &text));
    MOSAIC_TRY_ASSIGN(const JsonValue sidecar, JsonValue::Parse(text));
    const auto source = sidecar.Find("source");
    const auto entries = sidecar.Find("entry_points");
    if (!source || !entries || entries->Size() != 1u) {
      continue; /* not made by cook-shader */
    }
    const std::string_view shader = file.substr(0u, file.size() - kSuffix.size());
    for (const rhi::ShaderStage stage : kStages) {
      const std::string ending = std::string(".") + ShaderStageName(stage);
      if (!shader.ends_with(ending)) {
        continue;
      }
      ShaderSourceRule rule{.name = std::string(shader.substr(0u, shader.size() - ending.size())),
                            .stage = stage};
      MOSAIC_TRY_ASSIGN(rule.source, source->AsString());
      const auto entry = entries->At(0u).Find("name");
      if (!entry) {
        break;
      }
      MOSAIC_TRY_ASSIGN(rule.entry, entry->AsString());
      rules.push_back(std::move(rule));
      break;
    }
  }
  if (rules.empty()) {
    return std::unexpected(
        Error{ErrorCategory::FileNotFound, "No cooked shader in '" + dir + "' names its source"});
  }
  return rules;
}
#else
[[nodiscard]] Error Disabled() {
  return Error{ErrorCategory::UnsupportedFormat,
               "Shader hot reload is disabled (MOSAIC_ENABLE_FILE_WATCHER=OFF)"};
}
#endif

} /* namespace */

const char *ShaderStageName(rhi::ShaderStage stage) noexcept {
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
  MOSAIC_LOG_INFO(logcat::LogRender, "Watching '{}' for shader changes", shader_dir_utf8_);
  return {};
#else
  (void)shader_dir;
  return std::unexpected(Disabled());
#endif
}

VoidResult ShaderHotReloader::WatchSources(ShaderRecompileConfig config) {
#if defined(MOSAIC_HAS_FILE_WATCHER)
  const bool from_sidecars = config.rules.empty();
  if (from_sidecars) {
    MOSAIC_TRY_ASSIGN(config.rules, RulesFromSidecars(config.output_dir));
  }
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
  rules_from_sidecars_ = from_sidecars;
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
    if (rules_from_sidecars_ && !subscribers_->Has(rule.name + "." + ShaderStageName(rule.stage))) {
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

ShaderSubscription ShaderHotReloader::Subscribe(std::string name, rhi::ShaderStage stage,
                                                ShaderReloadCallback on_reload) {
  ShaderSubscription token;
  token.list_ = subscribers_;
  token.id_ = subscribers_->next_id++;
  subscribers_->entries.push_back({token.id_, std::move(name), stage, std::move(on_reload)});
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
        MOSAIC_LOG_ERROR(logcat::LogRender, "{}; keeping the previous shader",
                         cooked.error().message);
      }
    }
  }

  const std::string_view extension = device.GetCaps().shader_extension;
  for (std::string &raw_name : incoming) {
    if (raw_name == "*") {
      for (const auto &entry : subscribers_->entries) {
        debounced_pending_[entry.name] = debounce_seconds_;
      }
      continue;
    }
    if (!raw_name.ends_with(extension)) {
      continue;
    }
    raw_name.resize(raw_name.size() - extension.size());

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
      MOSAIC_LOG_ERROR(logcat::LogRender,
                       "Reloading shader '{}' failed: {}; keeping the previous version", filename,
                       res.error().message);
    } else if (*res) {
      MOSAIC_LOG_INFO(logcat::LogRender, "Reloaded shader '{}'", filename);
      ++reloaded;
    } else {
      MOSAIC_LOG_WARN(logcat::LogRender, "Shader '{}' reloaded but no subscriber accepted it",
                      filename);
    }
  }
  return reloaded;
}

Result<bool> ShaderHotReloader::ReloadFileNow(rhi::RhiDevice &device, const std::string &name) {
  /* Snapshot the ids: callbacks may subscribe and unsubscribe. */
  std::vector<u64> targets;
  for (const auto &entry : subscribers_->entries) {
    if (entry.name == name) {
      targets.push_back(entry.id);
    }
  }
  if (targets.empty()) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "Shader '" + name + "' is not registered for hot reload"});
  }

  std::vector<std::byte> bytes;
  const rhi::DeviceCaps caps = device.GetCaps();
  const std::filesystem::path full_path =
      ResolveShaderPath(shader_dir_utf8_, std::string(name).append(caps.shader_extension));
  if (auto read_res = platform::fs::ReadFile(full_path, &bytes); !read_res)
    return std::unexpected(read_res.error());

  bool accepted = false;
  for (const u64 id : targets) {
    const auto entry =
        std::ranges::find(subscribers_->entries, id, &detail::ShaderSubscribers::Entry::id);
    if (entry == subscribers_->entries.end()) {
      continue;
    }
    const rhi::ShaderStage stage = entry->stage;
    const ShaderReloadCallback callback = entry->on_reload;

    const auto shader =
        device.CreateShader({.stage = stage, .format = caps.shader_format, .bytecode = bytes});
    if (!shader) {
      return std::unexpected(shader.error().WithContext("Creating shader module"));
    }
    if (callback && callback({.name = name,
                              .full_path = full_path.string(),
                              .stage = stage,
                              .new_shader = *shader})) {
      accepted = true;
    } else if (auto destroyed = device.Destroy(*shader); !destroyed) {
      MOSAIC_LOG_WARN(logcat::LogRender, "Destroying declined shader module for '{}' failed: {}",
                      name, destroyed.error().message);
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
  rules_from_sidecars_ = false;
  subscribers_->entries.clear();
  shader_dir_utf8_.clear();
  total_reloads_ = 0u;
}

} /* namespace mosaic::gfx */
