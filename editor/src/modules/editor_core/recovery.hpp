#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

namespace mosaic {
class App;
} // namespace mosaic

namespace mosaic::editor {

/// Keeps copies of documents with unsaved changes, so that a crash costs seconds of work, and
/// offers what an earlier run left behind. Every run has a directory of its own, which exists only
/// while there is something to keep. A run that is still alive touches its files all the time, and
/// that is how the ones of a crashed run are told apart. Main thread only.
class Recovery {
public:
  static constexpr f32 kCopySeconds = 30.0f; ///< Between two copies of a document.
  static constexpr f32 kBeatSeconds = 2.0f;  ///< Between two signs of life.
  static constexpr f32 kDeadSeconds = 7.0f;  ///< Without a sign of life, a run has crashed.

  /// `app` holds the services of editor.core.
  explicit Recovery(App &app) noexcept : app_(app) {}

  /// Keeps the copies in a UTF-8 directory and looks there for those of earlier runs. Empty keeps
  /// nothing.
  void Start(std::string_view directory);
  /// Call every frame, also while the window is minimized.
  void Update(f32 delta_seconds);
  /// Copies every document with unsaved changes at once.
  void WriteNow();
  /// The editor closes as it should: the user has decided about every change.
  void Finish();

  struct Document {
    std::string id{};
    std::string title{};
    std::string path{}; ///< Of the document itself; empty for one that was never saved.
    std::string file{}; ///< Name of the copy.
    u64 revision = 0u;  ///< Of the document when it was copied, in the run that made the copy.
  };
  struct Session {
    std::filesystem::path directory{};
    std::string project{}; ///< Its directory; empty without one.
    std::vector<Document> documents{};
  };
  /// What a crashed run left, once that is certain; null until then and when there is nothing.
  [[nodiscard]] const Session *Found() const noexcept { return found_ ? &*found_ : nullptr; }
  /// Opens the project and the documents as they were, with the changes unsaved. Asks about the
  /// present ones first. Copies that cannot be restored stay for the next start.
  void Restore();
  /// Deletes what was found.
  void Discard();
  /// Leaves it for the next start.
  void Later() noexcept { found_.reset(); }

private:
  struct Watched {
    std::filesystem::path directory{};
    std::filesystem::file_time_type beat{};
  };

  void Look();
  [[nodiscard]] VoidResult RestoreAll(const Session &session);

  App &app_;
  std::filesystem::path root_{};
  Session own_{};
  std::vector<Watched> watched_{};
  f32 watched_seconds_ = 0.0f;
  std::optional<Session> found_{};
  f32 until_copy_ = kCopySeconds;
  f32 until_beat_ = kBeatSeconds;
};

} // namespace mosaic::editor
