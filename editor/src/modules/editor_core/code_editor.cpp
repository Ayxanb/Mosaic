#include "modules/editor_core/code_editor.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <span>
#include <system_error>
#include <unordered_set>
#include <utility>

#include <mosaic/app/app.hpp>
#include <mosaic/base/json.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/platform/filesystem.hpp>

#include "modules/editor_core/asset_hooks.hpp"
#include "modules/editor_core/notifications.hpp"
#include "modules/editor_core/project.hpp"

namespace mosaic::editor {

namespace {

namespace fs = std::filesystem;

[[nodiscard]] Error Invalid(std::string message) {
  return Error{ErrorCategory::InvalidArgument, std::move(message)};
}

[[nodiscard]] std::string Utf8(const fs::path &path) {
  const auto text = path.u8string();
  return std::string(text.begin(), text.end());
}

[[nodiscard]] std::string Lower(std::string_view text) {
  std::string out(text);
  std::ranges::transform(out, out.begin(),
                         [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

[[nodiscard]] std::string EditorStem(std::string_view executable) {
  const fs::path p = PathFromUtf8<fs::path>(executable);
  return Lower(Utf8(p.stem()));
}

[[nodiscard]] std::string ReplaceAll(std::string text, std::string_view needle,
                                     std::string_view replacement) {
  size_t pos = 0u;
  while ((pos = text.find(needle, pos)) != std::string::npos) {
    text.replace(pos, needle.size(), replacement);
    pos += replacement.size();
  }
  return text;
}

[[nodiscard]] std::string FindOnPath(std::string_view name) {
  const char *env = std::getenv("PATH");
  if (env == nullptr || env[0] == '\0') {
    return {};
  }
#ifdef _WIN32
  constexpr char kSep = ';';
#else
  constexpr char kSep = ':';
#endif
  std::string_view remaining(env);
  std::error_code ec;
  while (!remaining.empty()) {
    const size_t sep = remaining.find(kSep);
    const std::string_view dir =
        sep == std::string_view::npos ? remaining : remaining.substr(0u, sep);
    if (!dir.empty()) {
      const fs::path candidate = PathFromUtf8<fs::path>(dir) / PathFromUtf8<fs::path>(name);
      if (fs::is_regular_file(candidate, ec)) {
        return Utf8(candidate);
      }
#ifdef _WIN32
      if (!candidate.has_extension()) {
        const fs::path exe =
            PathFromUtf8<fs::path>(dir) / PathFromUtf8<fs::path>(std::string(name) + ".exe");
        if (fs::is_regular_file(exe, ec)) {
          return Utf8(exe);
        }
      }
#endif
    }
    if (sep == std::string_view::npos) {
      break;
    }
    remaining.remove_prefix(sep + 1u);
  }
  return {};
}

#ifdef _WIN32
[[nodiscard]] std::string EnvVar(const char *name) {
  const char *val = std::getenv(name);
  return val != nullptr ? std::string(val) : std::string{};
}
#endif

void ReadStringArray(JsonView obj, std::string_view key, std::vector<std::string> &out) {
  const auto field = obj.Find(key);
  if (!field || !field->IsArray()) {
    return;
  }
  out.clear();
  for (u64 i = 0u; i < field->Size(); ++i) {
    if (const auto s = field->At(i).AsString()) {
      out.emplace_back(*s);
    }
  }
}

} // namespace

Result<CodeEditorConfig> LoadCodeEditorConfig(std::string_view file) {
  CodeEditorConfig cfg{};
  if (!platform::fs::Exists(file)) {
    return cfg;
  }
  std::string text;
  MOSAIC_TRY(platform::fs::ReadTextFile(file, &text));
  MOSAIC_TRY_ASSIGN(const JsonValue doc, JsonValue::Parse(text));
  if (!doc.IsObject()) {
    return std::unexpected(
        Error{ErrorCategory::ParseFailure, "code editor config must be a JSON object"});
  }
  if (const auto exe = doc.Find("executable")) {
    if (const auto s = exe->AsString()) {
      cfg.executable.assign(*s);
    }
  }
  if (const auto sdk = doc.Find("mosaic_sdk_dir")) {
    if (const auto s = sdk->AsString()) {
      cfg.mosaic_sdk_dir.assign(*s);
    }
  }
  ReadStringArray(doc.View(), "file_args", cfg.file_args);
  ReadStringArray(doc.View(), "project_args", cfg.project_args);
  return cfg;
}

VoidResult SaveCodeEditorConfig(std::string_view file, const CodeEditorConfig &config) {
  JsonValue doc = JsonValue::Object();
  (void)doc.Set("schema_version", JsonValue(1));
  (void)doc.Set("executable", JsonValue(std::string_view(config.executable)));
  (void)doc.Set("mosaic_sdk_dir", JsonValue(std::string_view(config.mosaic_sdk_dir)));

  JsonValue file_args = JsonValue::Array();
  for (const std::string &arg : config.file_args) {
    (void)file_args.Push(JsonValue(std::string_view(arg)));
  }
  (void)doc.Set("file_args", std::move(file_args));

  JsonValue project_args = JsonValue::Array();
  for (const std::string &arg : config.project_args) {
    (void)project_args.Push(JsonValue(std::string_view(arg)));
  }
  (void)doc.Set("project_args", std::move(project_args));

  const fs::path target = PathFromUtf8<fs::path>(file);
  if (const fs::path parent = target.parent_path(); !parent.empty()) {
    MOSAIC_TRY(platform::fs::CreateDirectories(parent));
  }
  const std::string text = doc.Dump(2) + "\n";
  return platform::fs::WriteFileAtomic(target, std::as_bytes(std::span(text)));
}

std::vector<DetectedCodeEditor> DetectInstalledCodeEditors() {
  std::vector<DetectedCodeEditor> found;
  std::unordered_set<std::string> seen;
  std::error_code ec;

  const auto add_if_exists = [&](std::string_view name, const fs::path &path) {
    if (path.empty() || !fs::is_regular_file(path, ec)) {
      return;
    }
    const std::string utf8 = Utf8(path.lexically_normal());
    if (seen.insert(Lower(utf8)).second) {
      found.push_back({.name = std::string(name), .executable = utf8});
    }
  };
  const auto add_from_path = [&](std::string_view name, std::string_view exe) {
    const std::string hit = FindOnPath(exe);
    if (!hit.empty()) {
      add_if_exists(name, PathFromUtf8<fs::path>(hit));
    }
  };

#ifdef _WIN32
  const std::string local_app = EnvVar("LOCALAPPDATA");
  const std::string pf = EnvVar("ProgramFiles");
  const std::string pf86 = EnvVar("ProgramFiles(x86)");
  if (!local_app.empty()) {
    const fs::path base = PathFromUtf8<fs::path>(local_app) / "Programs";
    add_if_exists("Visual Studio Code", base / "Microsoft VS Code" / "Code.exe");
    add_if_exists("VS Code Insiders", base / "Microsoft VS Code Insiders" / "Code - Insiders.exe");
    add_if_exists("Cursor", base / "cursor" / "Cursor.exe");
    add_if_exists("Windsurf", base / "Windsurf" / "Windsurf.exe");
    add_if_exists("Zed", base / "Zed" / "Zed.exe");
  }
  if (!pf.empty()) {
    const fs::path base = PathFromUtf8<fs::path>(pf);
    add_if_exists("Visual Studio Code", base / "Microsoft VS Code" / "Code.exe");
    add_if_exists("Sublime Text", base / "Sublime Text" / "sublime_text.exe");
    add_if_exists("Sublime Text 3", base / "Sublime Text 3" / "sublime_text.exe");
    add_if_exists("Notepad++", base / "Notepad++" / "notepad++.exe");
    // Visual Studio editions
    for (const char *ver : {"2026", "2022", "2019"}) {
      for (const char *ed : {"Community", "Professional", "Enterprise", "Preview"}) {
        add_if_exists(std::string("Visual Studio ") + ver + " " + ed,
                      base / "Microsoft Visual Studio" / ver / ed / "Common7" / "IDE" /
                          "devenv.exe");
      }
    }
    // JetBrains installs
    const fs::path jb = base / "JetBrains";
    if (fs::is_directory(jb, ec)) {
      for (fs::directory_iterator it(jb, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_directory(ec)) {
          continue;
        }
        const std::string dir_name = Utf8(it->path().filename());
        if (dir_name.starts_with("CLion")) {
          add_if_exists("CLion", it->path() / "bin" / "clion64.exe");
        } else if (dir_name.starts_with("Rider")) {
          add_if_exists("Rider", it->path() / "bin" / "rider64.exe");
        }
      }
    }
  }
  if (!pf86.empty()) {
    const fs::path base = PathFromUtf8<fs::path>(pf86);
    add_if_exists("Notepad++", base / "Notepad++" / "notepad++.exe");
  }
  add_from_path("Fresh", "fresh.exe");
  add_from_path("Neovim", "nvim.exe");
  add_from_path("Helix", "hx.exe");
  add_from_path("Kate", "kate.exe");
  add_from_path("Zed", "zed.exe");
  add_from_path("Sublime Text", "subl.exe");
#else
  add_from_path("Visual Studio Code", "code");
  add_from_path("VS Code Insiders", "code-insiders");
  add_from_path("VSCodium", "codium");
  add_from_path("Cursor", "cursor");
  add_from_path("Windsurf", "windsurf");
  add_from_path("CLion", "clion");
  add_from_path("Rider", "rider");
  add_from_path("Zed", "zed");
  add_from_path("Sublime Text", "subl");
  add_from_path("Fresh", "fresh");
  add_from_path("Neovim", "nvim");
  add_from_path("Helix", "hx");
  add_from_path("Kate", "kate");
#endif
  return found;
}

std::vector<std::string> DefaultFileArgsForEditor(std::string_view executable) {
  const std::string stem = EditorStem(executable);
  if (stem == "code" || stem == "code - insiders" || stem == "code-insiders" || stem == "codium" ||
      stem == "cursor" || stem == "windsurf") {
    return {"{project}", "-g", "{file}:{line}"};
  }
  if (stem == "devenv") {
    return {"/Edit", "{file}"};
  }
  if (stem == "clion" || stem == "clion64" || stem == "rider" || stem == "rider64") {
    return {"{project}", "--line", "{line}", "{file}"};
  }
  if (stem == "zed") {
    return {"{project}", "{file}:{line}"};
  }
  if (stem == "subl" || stem == "sublime_text") {
    return {"{file}:{line}"};
  }
  if (stem == "notepad++") {
    return {"-n{line}", "{file}"};
  }
  return {"{file}"};
}

std::vector<std::string> DefaultProjectArgsForEditor(std::string_view executable) {
  const std::string stem = EditorStem(executable);
  if (stem == "notepad++") {
    return {"-openFoldersAsWorkspace", "{project}"};
  }
  return {"{project}"};
}

std::vector<std::string> ExpandEditorArgs(std::span<const std::string> tmpl,
                                          std::string_view project_root, std::string_view file_path,
                                          u32 line) {
  const std::string line_str = std::to_string(line == 0u ? 1u : line);
  std::vector<std::string> out;
  out.reserve(tmpl.size());
  for (const std::string &token : tmpl) {
    if (token == "{project}" && project_root.empty()) {
      continue;
    }
    std::string expanded = ReplaceAll(token, "{project}", project_root);
    expanded = ReplaceAll(std::move(expanded), "{file}", file_path);
    expanded = ReplaceAll(std::move(expanded), "{line}", line_str);
    if (!expanded.empty()) {
      out.push_back(std::move(expanded));
    }
  }
  return out;
}

std::vector<std::string> SplitArgsLine(std::string_view text) {
  std::vector<std::string> args;
  size_t i = 0u;
  while (i < text.size()) {
    while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) {
      ++i;
    }
    if (i >= text.size()) {
      break;
    }
    std::string token;
    bool in_quotes = false;
    while (i < text.size()) {
      const char c = text[i];
      if (c == '"') {
        in_quotes = !in_quotes;
        ++i;
        continue;
      }
      if (!in_quotes && std::isspace(static_cast<unsigned char>(c))) {
        break;
      }
      token.push_back(c);
      ++i;
    }
    if (!token.empty()) {
      args.push_back(std::move(token));
    }
  }
  return args;
}

std::string JoinArgsLine(std::span<const std::string> args) {
  std::string out;
  for (const std::string &arg : args) {
    if (!out.empty()) {
      out.push_back(' ');
    }
    if (arg.find_first_of(" \t\"") != std::string::npos) {
      out.push_back('"');
      out.append(arg);
      out.push_back('"');
    } else {
      out.append(arg);
    }
  }
  return out;
}

VoidResult CodeEditorService::SetSettingsFile(std::string file) {
  settings_file_ = std::move(file);
  if (settings_file_.empty()) {
    return {};
  }
  MOSAIC_TRY_ASSIGN(config_, LoadCodeEditorConfig(settings_file_));
  return {};
}

VoidResult CodeEditorService::SetConfig(CodeEditorConfig config) {
  config_ = std::move(config);
  if (!settings_file_.empty()) {
    return SaveCodeEditorConfig(settings_file_, config_);
  }
  return {};
}

void CodeEditorService::SetLauncher(LauncherFn launcher) { launcher_ = std::move(launcher); }

VoidResult CodeEditorService::Launch(const platform::ProcessDesc &desc) const {
  if (launcher_) {
    return launcher_(desc);
  }
  return platform::LaunchDetached(desc);
}

VoidResult CodeEditorService::OpenProject(std::string_view project_root) const {
  if (!IsConfigured()) {
    return std::unexpected(
        Invalid("no code editor is configured; choose an executable in Project & Code Settings"));
  }
  if (project_root.empty()) {
    return std::unexpected(Invalid("no project directory given"));
  }
  const std::vector<std::string> tmpl = config_.project_args.empty()
                                            ? DefaultProjectArgsForEditor(config_.executable)
                                            : config_.project_args;
  return Launch({.program = config_.executable,
                 .args = ExpandEditorArgs(tmpl, project_root, {}, 0u),
                 .working_directory = std::string(project_root)});
}

VoidResult CodeEditorService::OpenFile(std::string_view project_root, std::string_view disk_path,
                                       u32 line) const {
  if (!IsConfigured()) {
    return std::unexpected(
        Invalid("no code editor is configured; choose an executable in Project & Code Settings"));
  }
  if (disk_path.empty()) {
    return std::unexpected(Invalid("no file path given"));
  }
  const std::vector<std::string> tmpl =
      config_.file_args.empty() ? DefaultFileArgsForEditor(config_.executable) : config_.file_args;
  return Launch({.program = config_.executable,
                 .args = ExpandEditorArgs(tmpl, project_root, disk_path, line),
                 .working_directory = std::string(project_root)});
}

VoidResult CodeEditorService::OpenVirtualFile(const ProjectManager &project,
                                              std::string_view virtual_path, u32 line) const {
  const std::string disk = project.DiskPath(virtual_path);
  if (disk.empty()) {
    return std::unexpected(Error{ErrorCategory::FileNotFound, "'" + std::string(virtual_path) +
                                                                  "' is not a loose file on disk"});
  }
  return OpenFile(project.Root(), disk, line);
}

bool RequireCodeEditor(App &app) {
  const auto *editor = app.Query<CodeEditorService>();
  if (editor != nullptr && editor->IsConfigured()) {
    return true;
  }
  if (auto *notices = app.Query<Notifications>()) {
    notices->Post("code_editor", NoticeLevel::Info, "No code editor configured",
                  "Set an executable in Project & Code Settings.");
  }
  if (const auto *hooks = app.Query<AssetHooks>(); hooks && hooks->open_project_settings) {
    hooks->open_project_settings(1);
  }
  return false;
}

void OpenInCodeEditor(App &app, std::string_view disk_path, u32 line) {
  if (!RequireCodeEditor(app)) {
    return;
  }
  const VoidResult opened = app.Query<CodeEditorService>()->OpenFile(
      app.Query<ProjectManager>()->Root(), disk_path, line);
  if (auto *notices = app.Query<Notifications>(); !opened && notices != nullptr) {
    notices->Post("code_editor", NoticeLevel::Error, "Cannot open in code editor",
                  opened.error().message);
  }
}

} // namespace mosaic::editor
