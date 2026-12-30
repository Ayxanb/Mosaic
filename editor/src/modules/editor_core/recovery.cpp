#include "modules/editor_core/recovery.hpp"

#include <algorithm>
#include <format>
#include <random>
#include <span>
#include <system_error>

#include <mosaic/app/app.hpp>
#include <mosaic/base/json.hpp>
#include <mosaic/base/logging.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/platform/filesystem.hpp>

#include "modules/editor_core/notifications.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/unsaved_changes.hpp"

namespace mosaic::editor {

MOSAIC_LOG_CATEGORY(LogRecovery, "Recovery", ::mosaic::logging::Priority::Info);

namespace {

namespace fs = std::filesystem;

constexpr const char *kSessionFile = "session.json";
constexpr const char *kNotice = "recovery";

[[nodiscard]] std::string Utf8(const fs::path &path) {
  const auto text = path.u8string();
  return std::string(text.begin(), text.end());
}

[[nodiscard]] std::string Text(JsonView object, std::string_view key) {
  const auto value = object.Find(key);
  return value ? std::string(value->AsString().value_or(std::string_view())) : std::string();
}

[[nodiscard]] VoidResult WriteSession(const Recovery::Session &session) {
  JsonValue documents = JsonValue::Array();
  for (const Recovery::Document &document : session.documents) {
    JsonValue entry = JsonValue::Object();
    (void)entry.Set("id", JsonValue(std::string_view(document.id)));
    (void)entry.Set("title", JsonValue(std::string_view(document.title)));
    (void)entry.Set("path", JsonValue(std::string_view(document.path)));
    (void)entry.Set("file", JsonValue(std::string_view(document.file)));
    MOSAIC_TRY(documents.Push(std::move(entry)));
  }
  JsonValue root = JsonValue::Object();
  (void)root.Set("schema_version", JsonValue(1));
  (void)root.Set("project", JsonValue(std::string_view(session.project)));
  (void)root.Set("documents", std::move(documents));
  const std::string text = root.Dump(2) + "\n";
  return platform::fs::WriteFileAtomic(session.directory / kSessionFile,
                                       std::as_bytes(std::span(text)));
}

// Without documents when the directory has no readable session or no copies.
[[nodiscard]] Recovery::Session ReadSession(const fs::path &directory) {
  Recovery::Session session{.directory = directory};
  std::string text;
  if (!platform::fs::ReadTextFile(directory / kSessionFile, &text)) {
    return session;
  }
  const auto root = JsonValue::Parse(text);
  if (!root) {
    return session;
  }
  session.project = Text(root->View(), "project");
  if (const auto documents = root->Find("documents"); documents && documents->IsArray()) {
    for (u64 i = 0u; i < documents->Size(); ++i) {
      const JsonView entry = documents->At(i);
      Recovery::Document document{.id = Text(entry, "id"),
                                  .title = Text(entry, "title"),
                                  .path = Text(entry, "path"),
                                  .file = Text(entry, "file")};
      if (!document.id.empty() && !document.file.empty() &&
          platform::fs::Exists(directory / PathFromUtf8<fs::path>(document.file))) {
        session.documents.push_back(std::move(document));
      }
    }
  }
  return session;
}

void Remove(const fs::path &directory) {
  std::error_code ec;
  fs::remove_all(directory, ec);
  if (ec) {
    MOSAIC_LOG_WARN(LogRecovery, "'{}' is not deleted: {}", Utf8(directory), ec.message());
  }
}

} // namespace

void Recovery::Start(std::string_view directory) {
  if (directory.empty()) {
    return;
  }
  root_ = PathFromUtf8<fs::path>(directory);
  std::random_device random;
  own_.directory = root_ / std::format("{:08x}{:08x}", random(), random());
  std::error_code ec;
  for (fs::directory_iterator it(root_, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code entry_ec;
    if (it->is_directory(entry_ec)) {
      watched_.push_back({it->path(), fs::last_write_time(it->path() / kSessionFile, entry_ec)});
    }
  }
}

void Recovery::Update(f32 delta_seconds) {
  if (root_.empty()) {
    return;
  }
  if (!watched_.empty()) {
    watched_seconds_ += delta_seconds;
    if (watched_seconds_ >= kDeadSeconds) {
      Look();
    }
  }
  until_copy_ -= delta_seconds;
  until_beat_ -= delta_seconds;
  if (until_beat_ <= 0.0f) {
    until_beat_ = kBeatSeconds;
    if (!own_.documents.empty()) {
      std::error_code ec;
      fs::last_write_time(own_.directory / kSessionFile, fs::file_time_type::clock::now(), ec);
      // A copy that is older than the file would take back what was saved since.
      const auto &documents = app_.Query<UnsavedChanges>()->Documents();
      const bool saved = std::ranges::any_of(own_.documents, [&](const Document &copied) {
        const auto it = std::ranges::find(documents, copied.id, &UnsavedDocument::id);
        return it == documents.end() || !it->is_dirty() || it->copy.path() != copied.path;
      });
      if (saved) {
        until_copy_ = 0.0f;
      }
    }
  }
  if (until_copy_ <= 0.0f) {
    WriteNow();
  }
}

void Recovery::WriteNow() {
  until_copy_ = kCopySeconds;
  if (root_.empty()) {
    return;
  }
  const std::vector<Document> before = std::exchange(own_.documents, {});
  bool changed = false;
  for (const UnsavedDocument &document : app_.Query<UnsavedChanges>()->Documents()) {
    if (!document.copy.write || !document.is_dirty()) {
      continue;
    }
    Document copied{.id = document.id,
                    .title = document.title(),
                    .path = document.copy.path(),
                    .file = document.id + ".copy",
                    .revision = document.copy.revision()};
    const fs::path file = own_.directory / PathFromUtf8<fs::path>(copied.file);
    const auto old = std::ranges::find(before, document.id, &Document::id);
    if (old == before.end() || old->revision != copied.revision || old->path != copied.path ||
        !platform::fs::Exists(file)) {
      changed = true;
      VoidResult written = platform::fs::CreateDirectories(own_.directory);
      if (written) {
        written = document.copy.write(Utf8(file));
      }
      if (!written) {
        MOSAIC_LOG_WARN(LogRecovery, "'{}' has no recovery copy: {}", copied.title,
                        written.error().message);
        continue;
      }
    }
    own_.documents.push_back(std::move(copied));
  }
  if (own_.documents.empty()) {
    if (!before.empty()) {
      Remove(own_.directory);
    }
    return;
  }
  if (changed || own_.documents.size() != before.size()) {
    own_.project = app_.Query<ProjectManager>()->Root();
    if (const VoidResult written = WriteSession(own_); !written) {
      MOSAIC_LOG_WARN(LogRecovery, "The recovery copies are not listed: {}",
                      written.error().message);
    }
  }
}

void Recovery::Finish() {
  if (!root_.empty() && !own_.documents.empty()) {
    own_.documents.clear();
    Remove(own_.directory);
  }
  root_.clear();
}

// One session at a time, the latest first; the others are offered by later starts.
void Recovery::Look() {
  std::ranges::sort(watched_, std::ranges::greater{}, &Watched::beat);
  for (const Watched &watched : std::exchange(watched_, {})) {
    std::error_code ec;
    if (fs::last_write_time(watched.directory / kSessionFile, ec) != watched.beat) {
      continue; // another editor is running
    }
    Session session = ReadSession(watched.directory);
    if (session.documents.empty()) {
      Remove(watched.directory);
    } else if (!found_) {
      found_ = std::move(session);
    }
  }
}

VoidResult Recovery::RestoreAll(const Session &session) {
  auto &projects = *app_.Query<ProjectManager>();
  auto &scene = *app_.Query<SceneDocument>();
  if (projects.Root() != session.project) {
    scene.EndPlay(); // what plays reads the project's files
    if (session.project.empty()) {
      projects.Close();
    } else {
      MOSAIC_TRY(projects.Open(session.project));
    }
    scene.New();
  }
  const auto &documents = app_.Query<UnsavedChanges>()->Documents();
  VoidResult first{};
  for (const Document &copied : session.documents) {
    const auto it = std::ranges::find(documents, copied.id, &UnsavedDocument::id);
    if (it == documents.end() || !it->copy.restore) {
      continue;
    }
    const std::string file = Utf8(session.directory / PathFromUtf8<fs::path>(copied.file));
    if (VoidResult restored = it->copy.restore(file, copied.path); !restored && first) {
      first = std::unexpected(std::move(restored.error()).WithContext(copied.title));
    }
  }
  return first;
}

void Recovery::Restore() {
  if (!found_) {
    return;
  }
  Session session = *std::exchange(found_, std::nullopt);
  app_.Query<UnsavedChanges>()->Guard({}, [this, session = std::move(session)] {
    const VoidResult restored = RestoreAll(session);
    // The copies of this run come first, so that there is no moment without any.
    WriteNow();
    if (restored) {
      Remove(session.directory);
    }
    if (auto *notices = app_.Query<Notifications>()) {
      if (restored) {
        notices->Post(kNotice, NoticeLevel::Success, "The unsaved changes are back",
                      "Save them to keep them.");
      } else {
        notices->Post(kNotice, NoticeLevel::Error, "Not everything could be restored",
                      restored.error().message);
      }
    }
  });
}

void Recovery::Discard() {
  if (found_) {
    Remove(found_->directory);
    found_.reset();
  }
}

} // namespace mosaic::editor
