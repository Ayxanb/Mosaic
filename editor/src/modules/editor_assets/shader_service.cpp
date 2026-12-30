#include "modules/editor_assets/shader_service.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <format>
#include <mutex>
#include <utility>

#include <mosaic/base/hash.hpp>
#include <mosaic/base/json.hpp>
#include <mosaic/core/jobsystem.hpp>
#include <mosaic/platform/filesystem.hpp>

#include "modules/editor_assets/log.hpp"

namespace mosaic::editor {

namespace {

using Clock = std::chrono::steady_clock;

constexpr size_t kNoticeLines = 6u;

// One shader to compile, as found in the project's files.
struct Plan {
  std::string path{};   // virtual
  std::string source{}; // on disk; empty for a shader in a .zip
  std::string root{};   // the project's directory, which messages leave out
  std::vector<ShaderEntry> entries{};
  bool gone = false; // the file cannot be read any more
};

[[nodiscard]] std::string NoticeKey(std::string_view path) { return "shader:" + std::string(path); }

[[nodiscard]] std::string_view FileName(std::string_view path) {
  return path.substr(path.find_last_of("/\\") + 1u);
}

[[nodiscard]] std::string Slashes(std::string text) {
  std::ranges::replace(text, '\\', '/');
  return text;
}

// The plan for `path`; no entries when it is not a shader of its own.
[[nodiscard]] Plan PlanFor(const AssetSnapshot &snapshot, const std::string &path) {
  Plan plan{.path = path};
  const AssetFile *file = FindFile(snapshot.index, path);
  if (file == nullptr || file->kind != AssetKind::Shader) {
    return plan;
  }
  const Result<std::string> text = snapshot.content->ReadText(path);
  if (!text) {
    plan.gone = true;
    return plan;
  }
  plan.entries = ShaderEntries(*text);
  plan.source = DiskPath(snapshot.index.packs[file->packs.back()], path);
  for (const ProjectPack &pack : snapshot.index.packs) {
    if (pack.is_base) {
      plan.root = Slashes(pack.path) + "/";
    }
  }
  return plan;
}

// Whether a module of the preview's fullscreen pass could run without anything bound.
[[nodiscard]] bool NeedsNothing(const std::string &spv) {
  std::string text;
  if (!platform::fs::ReadTextFile(spv + ".json", &text)) {
    return false;
  }
  const Result<JsonValue> reflection = JsonValue::Parse(text);
  if (!reflection) {
    return false;
  }
  const auto empty = [&](std::string_view key) {
    const std::optional<JsonView> list = reflection->Find(key);
    return !list || list->Size() == 0u;
  };
  return empty("bindings") && empty("push_constants");
}

} // namespace

struct ShaderService::Jobs {
  struct Stage {
    std::string path;
    VoidResult result;
  };

  std::mutex mutex;
  std::vector<Plan> plans; // from the analysis
  std::vector<Stage> stages;
  std::atomic<bool> abandoned = false; // nobody waits for the results any more
  jobsystem::Counter running; // destroyed first, so that the jobs end before what they write
};

struct ShaderService::Shader {
  ShaderState state{};
  Plan plan{};
  std::optional<Plan> next{}; // asked for while the compilers ran
  std::vector<gfx::ShaderSubscription> subscriptions{};
  std::vector<std::string> failures{};
  std::string name{}; // of the compiled files
  Clock::time_point started{};
  u32 pending = 0u;
};

ShaderService::ShaderService(rhi::RhiDevice &device, gfx::ShaderHotReloader &reloader, Setup setup)
    : device_(device), reloader_(reloader), setup_(std::move(setup)),
      jobs_(std::make_unique<Jobs>()) {
  // Fails only for a missing directory, which the first pipeline then reports.
  (void)cache_.MountDirectory("editor.shaders", setup_.cache, 0);
}

ShaderService::~ShaderService() {
  jobs_->abandoned = true;
  abandoned_.clear();
  jobs_->running.Wait();
  for (auto &[path, shader] : shaders_) {
    Release(*shader);
  }
}

void ShaderService::Release(Shader &shader) {
  shader.subscriptions.clear();
  shader.state.pipeline.Destroy(device_);
}

void ShaderService::Reset(Notifications *notices) {
  jobs_->abandoned = true;
  if (jobs_->running.IsBusy()) {
    abandoned_.push_back(std::move(jobs_));
  }
  jobs_ = std::make_unique<Jobs>();
  for (auto &[path, shader] : shaders_) {
    Release(*shader);
    if (notices != nullptr) {
      notices->Dismiss(NoticeKey(path));
    }
  }
  shaders_.clear();
  unlisted_.clear();
  unlisted_since_.reset();
}

void ShaderService::Changed(const std::shared_ptr<const AssetSnapshot> &snapshot,
                            std::span<const std::string> changed) {
  std::vector<std::string> sources;
  if (std::ranges::find(changed, std::string_view("*")) != changed.end()) {
    for (const AssetFile &file : snapshot->index.files) {
      if (file.kind == AssetKind::Shader) {
        sources.push_back(file.path);
      }
    }
  } else {
    for (const std::string &path : changed) {
      if (KindOfPath(path) != AssetKind::Shader) {
        continue;
      }
      if (FindFile(snapshot->index, path) != nullptr) {
        sources.push_back(path);
      } else {
        unlisted_.push_back(path);
        unlisted_since_ = snapshot;
      }
    }
  }
  if (!sources.empty()) {
    Analyze(snapshot, std::move(sources), {});
  }
}

void ShaderService::Want(const std::shared_ptr<const AssetSnapshot> &snapshot,
                         std::string_view path) {
  if (shaders_.contains(path)) {
    return;
  }
  auto shader = std::make_unique<Shader>();
  shader->state.building = true;
  shaders_.emplace(path, std::move(shader));
  Analyze(snapshot, {}, std::string(path));
}

// Reading the project's shaders for what includes what is disk work, so a job does it.
void ShaderService::Analyze(const std::shared_ptr<const AssetSnapshot> &snapshot,
                            std::vector<std::string> changed, std::string wanted) {
  struct Request {
    std::shared_ptr<const AssetSnapshot> snapshot;
    std::vector<std::string> changed;
    std::string wanted;
  };
  auto request = std::make_shared<const Request>(snapshot, std::move(changed), std::move(wanted));
  Jobs *jobs = jobs_.get();
  jobs_->running.Submit([jobs, request = std::move(request)](const jobsystem::JobArgs &) {
    if (jobs->abandoned) {
      return;
    }
    const AssetSnapshot &project = *request->snapshot;
    std::vector<Plan> plans;
    if (!request->wanted.empty()) {
      plans.push_back(PlanFor(project, request->wanted));
    }
    const auto touched = [&](const std::string &path) {
      return std::ranges::contains(request->changed, path);
    };
    if (!request->changed.empty()) {
      for (const AssetFile &file : project.index.files) {
        if (file.kind != AssetKind::Shader) {
          continue;
        }
        const bool saved = touched(file.path);
        if (saved ||
            std::ranges::any_of(ShaderDependencies(*project.content, file.path), touched)) {
          // A saved file that lost its entry points or its existence must still be heard of.
          if (Plan plan = PlanFor(project, file.path); saved || !plan.entries.empty()) {
            plans.push_back(std::move(plan));
          }
        }
      }
    }
    const std::scoped_lock lock(jobs->mutex);
    std::ranges::move(plans, std::back_inserter(jobs->plans));
  });
}

void ShaderService::Start(Shader &shader, Notifications *notices) {
  shader.state.building = !shader.plan.entries.empty() && !shader.plan.source.empty();
  shader.failures.clear();
  if (!shader.state.building) {
    shader.state.built = true;
    shader.state.errors.clear();
    Release(shader);
    shader.state.picture_note = shader.plan.source.empty()
                                    ? "A shader in a .zip pack cannot be compiled."
                                    : "A file without entry points, for other shaders to include.";
    if (notices != nullptr) {
      notices->Dismiss(NoticeKey(shader.plan.path));
    }
    return;
  }
  shader.started = Clock::now();
  shader.pending = static_cast<u32>(shader.plan.entries.size());
  const std::string_view file = FileName(shader.plan.path);
  // By the file on disk: a compiler of the project before may still write one of the same path.
  shader.name = std::format("{:016x}_{}", base::Fnv1a64(shader.plan.source),
                            file.substr(0u, file.rfind('.')));
  for (const ShaderEntry &entry : shader.plan.entries) {
    auto request =
        std::make_shared<const CompileRequest>(CompileRequest{.cook = setup_.cook,
                                                              .include_dirs = setup_.include_dirs,
                                                              .source = shader.plan.source,
                                                              .output_dir = setup_.cache,
                                                              .name = shader.name,
                                                              .entry = entry});
    auto path = std::make_shared<const std::string>(shader.plan.path);
    Jobs *jobs = jobs_.get();
    jobs_->running.Submit(
        [jobs, request = std::move(request), path = std::move(path)](const jobsystem::JobArgs &) {
          if (jobs->abandoned) {
            return;
          }
          VoidResult result = CompileShader(*request);
          const std::scoped_lock lock(jobs->mutex);
          jobs->stages.push_back({*path, std::move(result)});
        },
        jobsystem::Priority::Background);
  }
}

void ShaderService::Update(const std::shared_ptr<const AssetSnapshot> &snapshot,
                           Notifications *notices) {
  std::erase_if(abandoned_,
                [](const std::unique_ptr<Jobs> &jobs) { return !jobs->running.IsBusy(); });
  if (!unlisted_.empty() && snapshot != unlisted_since_) {
    std::vector<std::string> added = std::move(unlisted_);
    unlisted_.clear();
    unlisted_since_.reset();
    std::erase_if(
        added, [&](const std::string &path) { return FindFile(snapshot->index, path) == nullptr; });
    if (!added.empty()) {
      Analyze(snapshot, std::move(added), {});
    }
  }
  std::vector<Plan> plans;
  std::vector<Jobs::Stage> stages;
  {
    const std::scoped_lock lock(jobs_->mutex);
    plans.swap(jobs_->plans);
    stages.swap(jobs_->stages);
  }
  for (Plan &plan : plans) {
    auto found = shaders_.find(plan.path);
    if (found == shaders_.end()) {
      if (plan.gone) {
        continue;
      }
      found = shaders_.emplace(plan.path, std::make_unique<Shader>()).first;
    }
    Shader &shader = *found->second;
    if (shader.pending > 0u) {
      shader.next = std::move(plan);
    } else {
      shader.plan = std::move(plan);
      Start(shader, notices);
    }
  }
  for (Jobs::Stage &stage : stages) {
    const auto found = shaders_.find(stage.path);
    if (found == shaders_.end()) {
      continue;
    }
    Shader &shader = *found->second;
    if (!stage.result) {
      shader.failures.push_back(std::move(stage.result.error().message));
    }
    if (--shader.pending > 0u) {
      continue;
    }
    if (shader.next) {
      // Saved again while compiling: these results are old already.
      shader.plan = std::move(*shader.next);
      shader.next.reset();
      Start(shader, notices);
    } else {
      Finish(found->first, shader, notices);
    }
  }
}

void ShaderService::Finish(const std::string &path, Shader &shader, Notifications *notices) {
  ShaderState &state = shader.state;
  state.building = false;
  state.built = true;
  state.errors.clear();
  for (const std::string &failure : shader.failures) {
    for (CompileError &error : ParseCompileLog(failure)) {
      if (!error.file.empty()) {
        error.file = Slashes(std::move(error.file));
        if (error.file.starts_with(shader.plan.root)) {
          error.file.erase(0u, shader.plan.root.size());
        }
      }
      // Stages that share the broken code report it once each.
      const bool known = std::ranges::any_of(state.errors, [&](const CompileError &other) {
        return other.file == error.file && other.line == error.line &&
               other.message == error.message;
      });
      if (!known) {
        state.errors.push_back(std::move(error));
      }
    }
  }
  if (state.errors.empty()) {
    if (const VoidResult loaded = Load(shader); !loaded) {
      state.errors.push_back({.message = loaded.error().message});
    }
  }
  MOSAIC_LOG_INFO(LogAssets, "Compiled {} in {:.0f} ms{}", path,
                  std::chrono::duration<f64, std::milli>(Clock::now() - shader.started).count(),
                  state.errors.empty() ? "" : " with errors");
  if (notices == nullptr) {
    return;
  }
  if (state.errors.empty()) {
    notices->Dismiss(NoticeKey(path));
    return;
  }
  std::string detail;
  for (size_t i = 0u; i < std::min(state.errors.size(), kNoticeLines); ++i) {
    const CompileError &error = state.errors[i];
    detail += detail.empty() ? "" : "\n";
    detail += error.file.empty() ? error.message
                                 : std::format("{}:{}: {}", error.file, error.line, error.message);
  }
  notices->Post(NoticeKey(path), NoticeLevel::Error,
                std::format("{} does not compile", FileName(path)), std::move(detail));
}

// Builds or reloads the pipeline from the files that the last build wrote.
VoidResult ShaderService::Load(Shader &shader) {
  ShaderState &state = shader.state;
  const ShaderEntry *vertex = nullptr;
  const ShaderEntry *fragment = nullptr;
  for (const ShaderEntry &entry : shader.plan.entries) {
    vertex = entry.stage == rhi::ShaderStage::Vertex ? &entry : vertex;
    fragment = entry.stage == rhi::ShaderStage::Fragment ? &entry : fragment;
  }
  state.picture_note.clear();
  if (vertex == nullptr || fragment == nullptr) {
    state.picture_note = "A picture needs a vertex and a fragment stage.";
  } else if (!NeedsNothing(setup_.cache + "/" + shader.name + ".vertex.spv") ||
             !NeedsNothing(setup_.cache + "/" + shader.name + ".fragment.spv")) {
    state.picture_note = "No picture: the shader reads resources that only its program binds.";
  }
  if (!state.picture_note.empty()) {
    Release(shader);
    return {};
  }
  const std::array<std::pair<std::string, rhi::ShaderStage>, 2> stages{
      {{shader.name + ".vertex", rhi::ShaderStage::Vertex},
       {shader.name + ".fragment", rhi::ShaderStage::Fragment}}};
  if (state.pipeline.IsValid()) {
    for (const auto &[file, stage] : stages) {
      MOSAIC_TRY_ASSIGN(const bool accepted,
                        reloader_.ReloadFileNow(device_, setup_.cache + "/" + file));
      if (!accepted) {
        return std::unexpected(
            Error{ErrorCategory::InvalidArgument, "the new shader does not fit the pipeline"});
      }
    }
    return {};
  }
  MOSAIC_TRY_ASSIGN(state.pipeline, gfx::ShaderPipeline::CreateFullscreen(
                                        device_, cache_,
                                        {.vertex_shader = stages[0].first,
                                         .fragment_shader = stages[1].first,
                                         .vertex_entry = vertex->name,
                                         .fragment_entry = fragment->name,
                                         .color_format = rhi::Format::R8G8B8A8_UNORM,
                                         .debug_name = "AssetShader"}));
  shader.subscriptions.clear();
  for (const auto &[file, stage] : stages) {
    shader.subscriptions.push_back(reloader_.Subscribe(
        setup_.cache + "/" + file, stage,
        [this, pipeline = &state.pipeline](const gfx::ShaderReloadEvent &event) {
          return pipeline->ReloadShader(device_, event.stage, event.new_shader).has_value();
        }));
  }
  return {};
}

const ShaderState *ShaderService::Find(std::string_view path) const {
  const auto found = shaders_.find(path);
  return found == shaders_.end() ? nullptr : &found->second->state;
}

} // namespace mosaic::editor
