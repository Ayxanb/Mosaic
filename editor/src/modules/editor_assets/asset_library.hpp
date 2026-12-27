#pragma once

#include <memory>
#include <span>
#include <string>
#include <vector>

#include <mosaic/base/defines.hpp>

#include "modules/editor_assets/asset_index.hpp"

namespace mosaic::editor {

/// The project's files at one moment, for reading on any thread.
struct AssetSnapshot {
  AssetIndex index{};
  std::vector<AssetNode> tree{}; ///< BuildTree(index).
  /// The paths of the index's files; never null.
  std::shared_ptr<const std::vector<std::string>> paths;
  std::shared_ptr<const Assets> content; ///< The packs of the index, mounted; never null.
};

/// Keeps a snapshot of the open project's files. It reads the disk on background jobs: when the
/// project's generation changes, when a file below the project directory does, and on Refresh.
/// Main thread only.
class AssetLibrary {
public:
  /// Writes that follow each other closer than this are one change.
  static constexpr f32 kSettleSeconds = 0.04f;

  /// `projects` must outlive the object.
  explicit AssetLibrary(const ProjectManager &projects);
  AssetLibrary(const AssetLibrary &) = delete;
  AssetLibrary &operator=(const AssetLibrary &) = delete;
  /// Waits for a running scan.
  ~AssetLibrary();

  void Update();
  /// Never null; empty without a project and until its first scan.
  [[nodiscard]] const std::shared_ptr<const AssetSnapshot> &Snapshot() const noexcept {
    return snapshot_;
  }
  /// Grows with every new snapshot.
  [[nodiscard]] u64 Revision() const noexcept { return revision_; }
  /// The virtual paths that changed on disk, as found by the last Update; "*" stands for any.
  [[nodiscard]] std::span<const std::string> Changed() const noexcept { return changed_; }
  void Refresh() noexcept { stale_ = true; }
  /// Until the first snapshot of the open project is there.
  [[nodiscard]] bool IsLoading() const noexcept {
    return loading_ || projects_.Generation() != generation_;
  }
  /// Why the last scan or the watch of the directory failed; empty if both work.
  [[nodiscard]] const std::string &Error() const noexcept {
    return scan_error_.empty() ? watch_error_ : scan_error_;
  }

private:
  struct Shared; // what the watcher's thread and the scan job write

  void Reopen();
  void Collect();
  void Scan();

  const ProjectManager &projects_;
  std::unique_ptr<Shared> shared_;
  std::shared_ptr<const AssetSnapshot> snapshot_;
  std::vector<std::string> changed_{};
  std::string scan_error_{};
  std::string watch_error_{};
  u64 generation_ = 0u;
  u64 revision_ = 0u;
  bool stale_ = false;
  bool loading_ = false;
};

} // namespace mosaic::editor
