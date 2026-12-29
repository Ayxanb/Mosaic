#include "modules/editor_play/game_build.hpp"

#include <filesystem>
#include <format>
#include <span>
#include <utility>

#include <mosaic/app/app.hpp>
#include <mosaic/base/path_arg.hpp>

#include "modules/editor_core/notifications.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_play/game_library.hpp"

namespace mosaic::editor {

namespace {

namespace fs = std::filesystem;

constexpr const char *kNotice = "build";

void Notify(App &app, NoticeLevel level, std::string title, std::string detail = {}) {
  if (auto *notices = app.Query<Notifications>()) {
    notices->Post(kNotice, level, std::move(title), std::move(detail));
  }
}

// A name is looked up in PATH; a relative path means one inside the project.
[[nodiscard]] std::string Program(const std::string &program, const std::string &root) {
  const fs::path path = PathFromUtf8<fs::path>(program);
  if (!path.has_parent_path() || path.is_absolute()) {
    return program;
  }
  const auto joined = (PathFromUtf8<fs::path>(root) / path).lexically_normal().u8string();
  return std::string(joined.begin(), joined.end());
}

[[nodiscard]] std::string Line(const GameCommand &command) {
  std::string line = ">";
  for (const std::string &part : command) {
    line += ' ';
    line += part.find(' ') == std::string::npos && !part.empty() ? part : '"' + part + '"';
  }
  return line;
}

} // namespace

void GameBuild::Toggle() {
  if (IsRunning()) {
    Stop();
    return;
  }
  if (library_.BuildCommands().empty()) {
    return;
  }
  project_ = app_.Query<ProjectManager>()->Generation();
  if (library_.IsAllowed()) {
    Start();
  } else if (!library_.IsAnswered()) {
    waiting_ = true;
    library_.Ask();
  } else {
    Notify(app_, NoticeLevel::Warning, "The project's code is not allowed to run",
           "Load Game Code allows it.");
  }
}

void GameBuild::Update() {
  if ((waiting_ || IsRunning()) && app_.Query<ProjectManager>()->Generation() != project_) {
    waiting_ = false;
    if (IsRunning()) {
      Stop();
    }
  }
  if (waiting_ && library_.IsAnswered()) {
    waiting_ = false;
    if (library_.IsAllowed()) {
      Start();
    }
  }
  if (!process_) {
    return;
  }
  // The exit code first: what the program wrote before it ended is then all there to read.
  const std::optional<i32> code = process_->TryWait();
  output_.Append(process_->ReadOutput());
  if (!code) {
    KeepNotice();
    return;
  }
  output_.Finish();
  process_.reset();
  if (*code != 0) {
    Fail(std::format("'{}' ended with code {}", commands_[next_].front(), *code));
  } else if (++next_ < commands_.size()) {
    StartCommand();
  } else {
    output_.Add("Build succeeded.", OutputKind::Command);
    Notify(app_, NoticeLevel::Success, "The game is built");
  }
}

// It would expire while the build still runs. One that the user dismissed stays away.
void GameBuild::KeepNotice() {
  const auto *notices = app_.Query<Notifications>();
  if (notices == nullptr) {
    return;
  }
  for (const Notice &notice : notices->Active()) {
    if (notice.key == kNotice && notice.age_seconds > 0.5f * Notifications::kLifetimeSeconds) {
      NotifyBuilding();
      return;
    }
  }
}

void GameBuild::NotifyBuilding() {
  Notify(app_, NoticeLevel::Info, "Building the game", commands_[next_].front());
}

std::vector<std::string> GameBuild::Directories() const {
  const auto text = PathFromUtf8<fs::path>(library_.Path()).parent_path().u8string();
  return {app_.Query<ProjectManager>()->Root(), std::string(text.begin(), text.end())};
}

bool GameBuild::TakeFailure() noexcept { return std::exchange(failed_, false); }

void GameBuild::Start() {
  const auto commands = library_.BuildCommands();
  if (commands.empty()) {
    return; // game.json changed while the user was asked
  }
  commands_.assign(commands.begin(), commands.end());
  output_.Clear();
  next_ = 0u;
  StartCommand();
}

void GameBuild::StartCommand() {
  const GameCommand &command = commands_[next_];
  const std::string &root = app_.Query<ProjectManager>()->Root();
  output_.Add(Line(command), OutputKind::Command);
  Result<platform::Process> started =
      platform::Process::Start({.program = Program(command.front(), root),
                                .args = {command.begin() + 1, command.end()},
                                .working_directory = root,
                                .capture_output = true});
  if (!started) {
    Fail(std::format("'{}' cannot be started: {}", command.front(), started.error().message));
    return;
  }
  process_.emplace(std::move(*started));
  NotifyBuilding();
}

void GameBuild::Fail(const std::string &reason) {
  failed_ = true;
  output_.Add("error: " + reason, OutputKind::Error);
  Notify(app_, NoticeLevel::Error, "The build failed", reason);
}

void GameBuild::Stop() {
  process_->Terminate();
  output_.Append(process_->ReadOutput());
  process_.reset();
  output_.Add("Build stopped.", OutputKind::Command);
  Notify(app_, NoticeLevel::Info, "Build stopped");
}

} // namespace mosaic::editor
