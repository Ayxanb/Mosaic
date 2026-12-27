#include "modules/editor_assets/asset_library.hpp"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <optional>
#include <utility>

#include <mosaic/core/jobsystem.hpp>
#include <mosaic/platform/file_watcher.hpp>

namespace mosaic::editor {

namespace {

using Clock = std::chrono::steady_clock;

[[nodiscard]] std::shared_ptr<const AssetSnapshot> Empty() {
  auto snapshot = std::make_shared<AssetSnapshot>();
  snapshot->tree = BuildTree(snapshot->index);
  snapshot->content = std::make_shared<Assets>();
  snapshot->paths = std::make_shared<std::vector<std::string>>();
  return snapshot;
}

[[nodiscard]] Result<std::shared_ptr<const AssetSnapshot>> Read(std::vector<ProjectPack> packs) {
  auto snapshot = std::make_shared<AssetSnapshot>();
  MOSAIC_TRY_ASSIGN(snapshot->content, MountPacks(packs));
  MOSAIC_TRY_ASSIGN(snapshot->index, ScanAssets(std::move(packs)));
  snapshot->tree = BuildTree(snapshot->index);
  auto paths = std::make_shared<std::vector<std::string>>();
  paths->reserve(snapshot->index.files.size());
  for (const AssetFile &file : snapshot->index.files) {
    paths->push_back(file.path);
  }
  snapshot->paths = std::move(paths);
  return std::shared_ptr<const AssetSnapshot>(std::move(snapshot));
}

} // namespace

struct AssetLibrary::Shared {
  std::mutex mutex;
  // From the watcher's thread: paths below the project directory, and when the last one came.
  std::vector<std::string> names;
  Clock::time_point last{};
  // From the scan job.
  std::optional<Result<std::shared_ptr<const AssetSnapshot>>> scanned;
  std::vector<ProjectPack> packs; // what the job reads
  u64 generation = 0u;            // of those packs

  // Destroyed first, so that the job and the watcher end before what they write.
  jobsystem::Counter scan;
  std::unique_ptr<platform::FileWatcher> watcher;
};

AssetLibrary::AssetLibrary(const ProjectManager &projects)
    : projects_(projects), shared_(std::make_unique<Shared>()), snapshot_(Empty()) {}

AssetLibrary::~AssetLibrary() {
  shared_->watcher.reset();
  shared_->scan.Wait();
}

void AssetLibrary::Update() {
  changed_.clear();
  if (projects_.Generation() != generation_) {
    Reopen();
  }
  std::vector<std::string> names;
  {
    const std::scoped_lock lock(shared_->mutex);
    if (!shared_->names.empty() &&
        Clock::now() - shared_->last >= std::chrono::duration<f32>(kSettleSeconds)) {
      names.swap(shared_->names);
    }
  }
  for (const std::string &name : names) {
    std::string path = VirtualPathOf(projects_.Packs(), name);
    if (!path.empty() && !std::ranges::contains(changed_, path)) {
      changed_.push_back(std::move(path));
    }
  }
  stale_ = stale_ || !changed_.empty();
  // Asked before Collect: a scan that ends between the two would be taken for one of the next.
  const bool idle = shared_->scan.PendingCount() == 0u;
  Collect();
  if (stale_ && idle) {
    Scan();
  }
}

void AssetLibrary::Reopen() {
  generation_ = projects_.Generation();
  shared_->watcher.reset();
  {
    const std::scoped_lock lock(shared_->mutex);
    shared_->names.clear();
  }
  scan_error_.clear();
  watch_error_.clear();
  snapshot_ = Empty();
  ++revision_;
  stale_ = projects_.IsOpen();
  loading_ = projects_.IsOpen();
  if (!projects_.IsOpen()) {
    return;
  }
  Shared *shared = shared_.get();
  shared_->watcher = platform::FileWatcher::Create(
      projects_.Root(),
      [shared](std::vector<std::string> names) {
        const std::scoped_lock lock(shared->mutex);
        std::ranges::move(names, std::back_inserter(shared->names));
        shared->last = Clock::now();
      },
      true);
  if (!shared_->watcher) {
    watch_error_ = "Changes on disk are not noticed: the project directory cannot be watched.";
  }
}

void AssetLibrary::Scan() {
  stale_ = false;
  shared_->packs.assign(projects_.Packs().begin(), projects_.Packs().end());
  shared_->generation = generation_;
  Shared *shared = shared_.get();
  shared_->scan.Submit(
      [shared](const jobsystem::JobArgs &) {
        auto scanned = Read(shared->packs);
        const std::scoped_lock lock(shared->mutex);
        shared->scanned.emplace(std::move(scanned));
      },
      jobsystem::Priority::Background);
}

void AssetLibrary::Collect() {
  std::optional<Result<std::shared_ptr<const AssetSnapshot>>> scanned;
  {
    const std::scoped_lock lock(shared_->mutex);
    scanned.swap(shared_->scanned);
  }
  // A scan of a project that has since been closed or reopened is of no use.
  if (!scanned || shared_->generation != generation_) {
    return;
  }
  loading_ = false;
  if (!*scanned) {
    scan_error_ = scanned->error().message;
    return;
  }
  scan_error_.clear();
  snapshot_ = std::move(**scanned);
  ++revision_;
}

} // namespace mosaic::editor
