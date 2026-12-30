#include "mosaic/scene/scene_loader.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <deque>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include <mosaic/core/jobsystem.hpp>
#include <mosaic/ecs/transforms.hpp>
#include <mosaic/ecs/world_hierarchy.hpp>
#include <mosaic/ecs/world_origin.hpp>

#include <mosaic_internal/json_access.hpp>

#include "scene_contents.hpp"
#include "scene_log.hpp"

namespace mosaic::scene {

using mosaic::detail::JsonAccess;

namespace {

/* Entities destroyed between two looks at the clock. */
constexpr u32 kDestroyBatch = 32u;

/* What a background job works on. The owner of the world reads the results once `done` is set. */
struct LoadJob {
  std::string path;
  glm::dvec3 position{0.0};
  std::atomic<bool> cancelled{false};
  std::atomic<bool> done{false};

  ecs::World staging;
  SceneContents contents;
  std::optional<Error> error;
};

[[nodiscard]] VoidResult Prepare(LoadJob &job, const TypeRegistry &registry,
                                 const SceneLoader::ReadFn &read) {
  MOSAIC_TRY_ASSIGN(const JsonValue document, read(job.path));
  if (job.cancelled.load(std::memory_order_relaxed))
    return {};
  MOSAIC_TRY_ASSIGN(job.contents,
                    ReadSceneContents(job.staging, JsonAccess::Raw(document), registry));
  MOSAIC_TRY(ApplyLinks(job.staging, job.contents.links, job.contents.scene.entities));
  const glm::vec3 offset(job.position - job.staging.Origin());
  world::detail::TranslateTrees(job.staging, job.staging.Entities(), offset);
  /* Twice, so that the scene also has a previous frame in which it did not move. */
  world::UpdateTransforms(job.staging, 1u);
  world::UpdateTransforms(job.staging, 2u);
  return {};
}

[[nodiscard]] ecs::Entity Moved(std::span<const ecs::Entity> moved, ecs::Entity old) noexcept {
  return old.IsValid() && old.index < moved.size() ? moved[old.index] : ecs::InvalidEntity;
}

/* Replaces the entities of the staging world in everything the document linked. */
void Relink(ecs::World &world, std::span<const ecs::Entity> moved, SceneContents &contents) {
  for (ecs::Entity &entity : contents.scene.entities) {
    entity = Moved(moved, entity);
    if (auto *link = world.TryGetUnmarked<ecs::HierarchyComponent>(entity)) {
      link->parent = Moved(moved, link->parent);
      link->first_child = Moved(moved, link->first_child);
      link->next_sibling = Moved(moved, link->next_sibling);
    }
  }
  for (const DocumentLinks::Field &link : contents.links.fields) {
    auto *component = static_cast<u8 *>(link.type->get(world, Moved(moved, link.owner)));
    MOSAIC_CHECK(component != nullptr, "A component of a loaded scene did not arrive");
    *reinterpret_cast<ecs::Entity *>(component + link.field->offset) =
        contents.scene.entities[link.target];
  }
}

class Deadline {
public:
  explicit Deadline(f32 milliseconds) : milliseconds_(milliseconds) {}
  [[nodiscard]] bool Passed() const {
    return std::chrono::duration<f32, std::milli>(Clock::now() - start_).count() >= milliseconds_;
  }

private:
  using Clock = std::chrono::steady_clock;
  Clock::time_point start_ = Clock::now();
  f32 milliseconds_;
};

} /* anonymous namespace */

struct SceneLoader::Impl {
  struct Slot {
    u32 version = 1u;
    SceneStatus status = SceneStatus::Unloaded;
    std::shared_ptr<LoadJob> job; /* while Loading */
    SceneLoadResult scene;        /* `entities` are those left to destroy while Unloading */
    std::optional<Error> error;
  };

  ecs::World &world;
  const TypeRegistry &registry;
  ReadFn read;
  u32 max_jobs;

  std::deque<Slot> slots;
  std::vector<u32> free_slots;
  std::vector<u32> loading;   /* in the order of the calls */
  std::vector<u32> unloading; /* likewise */
  std::deque<std::shared_ptr<LoadJob>> waiting;
  std::vector<std::shared_ptr<LoadJob>> running;
  jobsystem::Counter jobs; /* last, as its destructor waits for jobs that use the rest */

  Impl(ecs::World &w, const TypeRegistry &r, ReadFn fn, u32 max)
      : world(w), registry(r), read(std::move(fn)), max_jobs(std::max(max, 1u)) {}

  [[nodiscard]] const Slot *Find(SceneHandle scene) const noexcept {
    if (scene.index >= slots.size() || slots[scene.index].version != scene.version)
      return nullptr;
    return &slots[scene.index];
  }

  void Release(u32 index) {
    const u32 version = slots[index].version + 1u;
    slots[index] = Slot{.version = version};
    free_slots.push_back(index);
  }

  /* Every reference to a job ends here, so that what it made is freed on a background thread. */
  void Discard(std::shared_ptr<LoadJob> job) {
    jobs.Submit([job = std::move(job)](const jobsystem::JobArgs &) mutable { job.reset(); },
                jobsystem::Priority::Background);
  }

  void StartJobs() {
    std::erase_if(running, [this](std::shared_ptr<LoadJob> &job) {
      const bool done = job->done.load(std::memory_order_acquire);
      if (done)
        Discard(std::move(job));
      return done;
    });
    while (!waiting.empty() && running.size() < max_jobs) {
      std::shared_ptr<LoadJob> job = std::move(waiting.front());
      waiting.pop_front();
      job->staging.SetOrigin(world.Origin());
      running.push_back(job);
      jobs.Submit(
          [this, job = std::move(job)](const jobsystem::JobArgs &) {
            if (!job->cancelled.load(std::memory_order_relaxed)) {
              if (VoidResult prepared = Prepare(*job, registry, read); !prepared)
                job->error = std::move(prepared.error());
            }
            job->done.store(true, std::memory_order_release);
          },
          jobsystem::Priority::Background);
    }
  }

  void Bring(u32 index) {
    std::shared_ptr<LoadJob> job = std::move(slots[index].job);
    if (job->error) {
      MOSAIC_LOG_WARN(logcat::LogScene, "Scene '{}' failed to load: {}", job->path,
                      job->error->message);
      slots[index].status = SceneStatus::Failed;
      slots[index].error = std::move(job->error);
      return;
    }
    if (job->staging.Origin() != world.Origin()) {
      world::detail::TranslateTrees(job->staging, job->staging.Entities(),
                                    glm::vec3(job->staging.Origin() - world.Origin()));
    }
    world::EnsureHierarchyHooks(world);
    world.MoveEntitiesFrom(job->staging, [&](std::span<const ecs::Entity> moved) {
      Relink(world, moved, job->contents);
      world.Hierarchy().NotifyDirty();
      /* Before the hooks run, which may already unload the scene. */
      slots[index].status = SceneStatus::Loaded;
      slots[index].scene = std::move(job->contents.scene);
    });
    Discard(std::move(job));
  }

  /* Children come after their parent in most documents, and the last child is the first in the
     links of its parent: from the back, taking an entity out of the hierarchy stays cheap. */
  void DestroySome(const Deadline &deadline) {
    while (!unloading.empty()) {
      const u32 index = unloading.front();
      for (u32 i = 0u; i < kDestroyBatch && !slots[index].scene.entities.empty(); ++i) {
        const ecs::Entity entity = slots[index].scene.entities.back();
        slots[index].scene.entities.pop_back();
        world::DestroyEntity(world, entity);
      }
      if (slots[index].scene.entities.empty()) {
        unloading.erase(unloading.begin());
        Release(index);
      }
      if (deadline.Passed())
        return;
    }
  }
};

SceneLoader::SceneLoader(ecs::World &world, const TypeRegistry &registry, ReadFn read, u32 max_jobs)
    : impl_(std::make_unique<Impl>(world, registry, std::move(read), max_jobs)) {
  MOSAIC_CHECK(impl_->read, "SceneLoader requires a function that reads documents");
}

SceneLoader::~SceneLoader() {
  for (const std::shared_ptr<LoadJob> &job : impl_->running)
    job->cancelled.store(true, std::memory_order_relaxed);
}

SceneHandle SceneLoader::Load(std::string path, const glm::dvec3 &position) {
  u32 index = 0u;
  if (impl_->free_slots.empty()) {
    index = static_cast<u32>(impl_->slots.size());
    impl_->slots.emplace_back();
  } else {
    index = impl_->free_slots.back();
    impl_->free_slots.pop_back();
  }
  auto job = std::make_shared<LoadJob>();
  job->path = std::move(path);
  job->position = position;
  Impl::Slot &slot = impl_->slots[index];
  slot.status = SceneStatus::Loading;
  slot.job = job;
  impl_->loading.push_back(index);
  impl_->waiting.push_back(std::move(job));
  const SceneHandle scene{.index = index, .version = slot.version};
  impl_->StartJobs();
  return scene;
}

void SceneLoader::Unload(SceneHandle scene) {
  if (impl_->Find(scene) == nullptr)
    return;
  Impl::Slot &slot = impl_->slots[scene.index];
  switch (slot.status) {
  case SceneStatus::Loading: {
    std::shared_ptr<LoadJob> job = std::move(slot.job);
    job->cancelled.store(true, std::memory_order_relaxed);
    std::erase(impl_->loading, scene.index);
    std::erase(impl_->waiting, job);
    impl_->Release(scene.index);
    impl_->Discard(std::move(job));
    break;
  }
  case SceneStatus::Loaded:
    slot.status = SceneStatus::Unloading;
    impl_->unloading.push_back(scene.index);
    break;
  case SceneStatus::Failed:
    impl_->Release(scene.index);
    break;
  case SceneStatus::Unloading:
  case SceneStatus::Unloaded:
    break;
  }
}

SceneStatus SceneLoader::Status(SceneHandle scene) const noexcept {
  const Impl::Slot *slot = impl_->Find(scene);
  return slot != nullptr ? slot->status : SceneStatus::Unloaded;
}

const SceneLoadResult *SceneLoader::Contents(SceneHandle scene) const noexcept {
  const Impl::Slot *slot = impl_->Find(scene);
  return slot != nullptr && slot->status == SceneStatus::Loaded ? &slot->scene : nullptr;
}

const Error *SceneLoader::LoadError(SceneHandle scene) const noexcept {
  const Impl::Slot *slot = impl_->Find(scene);
  return slot != nullptr && slot->error ? &*slot->error : nullptr;
}

bool SceneLoader::IsBusy() const noexcept {
  return !impl_->loading.empty() || !impl_->unloading.empty();
}

void SceneLoader::Update(f32 max_milliseconds) {
  const Deadline deadline(max_milliseconds);
  impl_->StartJobs();
  /* By index, because a component hook may load and unload scenes. */
  for (size_t i = 0u; i < impl_->loading.size();) {
    const u32 index = impl_->loading[i];
    if (!impl_->slots[index].job->done.load(std::memory_order_acquire)) {
      ++i;
      continue;
    }
    impl_->loading.erase(impl_->loading.begin() + static_cast<std::ptrdiff_t>(i));
    impl_->Bring(index);
    if (deadline.Passed())
      break;
  }
  impl_->DestroySome(deadline);
}

void SceneLoader::Finish() {
  while (IsBusy()) {
    impl_->StartJobs();
    impl_->jobs.Wait();
    Update(std::numeric_limits<f32>::infinity());
  }
}

} /* namespace mosaic::scene */
