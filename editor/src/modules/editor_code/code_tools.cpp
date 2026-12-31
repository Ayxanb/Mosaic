#include "modules/editor_code/code_tools.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <format>
#include <system_error>
#include <utility>

#include <IconsLucide.h>
#include <imgui.h>

#include <mosaic/app/app.hpp>
#include <mosaic/base/path_arg.hpp>

#include "host/editor_services.hpp"
#include "modules/editor_core/asset_hooks.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/file_dialogs.hpp"
#include "modules/editor_core/notifications.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/theme_service.hpp"

namespace mosaic::editor {

namespace {

namespace fs = std::filesystem;

constexpr const char *kNotice = "code";

template <size_t N> void SetBuf(std::array<char, N> &buf, std::string_view text) {
  buf.fill('\0');
  const size_t n = std::min(text.size(), N - 1u);
  std::copy_n(text.data(), n, buf.data());
}

[[nodiscard]] f32 Px(f32 value) noexcept {
  return std::round(value * ImGui::GetStyle().FontScaleMain);
}

[[nodiscard]] std::string SanitizeIdentifier(std::string_view text) {
  std::string out;
  for (const char ch : text) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (c < 0x80u && std::isalnum(c)) {
      out.push_back(static_cast<char>(std::tolower(c)));
    } else if (!out.empty() && out.back() != '_') {
      out.push_back('_');
    }
  }
  while (out.ends_with('_')) {
    out.pop_back();
  }
  if (out.empty() || std::isdigit(static_cast<unsigned char>(out.front()))) {
    out = "game";
  }
  return out;
}

[[nodiscard]] std::string ProjectPackPrefix(const ProjectManager &project) {
  return SanitizeIdentifier(project.Packs().front().manifest.id);
}

// By CppFileTemplate.
constexpr std::array kTemplateLabels{
    "Header + Source (.hpp / .cpp)", "Header Only (.hpp)",       "Source Only (.cpp)",
    "Component Header (REFLECT)",    "ECS System (.hpp / .cpp)",
};

struct DirectoryRow {
  const char *label;
  std::string AssetDirectories::*directory;
};
constexpr std::array<DirectoryRow, CodeTools::kAssetDirectories> kDirectoryRows{{
    {"Scenes", &AssetDirectories::scenes},
    {"Animations", &AssetDirectories::animations},
    {"Materials", &AssetDirectories::materials},
    {"Prefabs", &AssetDirectories::prefabs},
    {"Shaders", &AssetDirectories::shaders},
    {"Meshes", &AssetDirectories::meshes},
    {"Textures", &AssetDirectories::textures},
    {"Audio", &AssetDirectories::sounds},
    {"Other", &AssetDirectories::other},
}};

[[nodiscard]] std::string ModuleDirectory(const ProjectConfig &config,
                                          const ProjectModuleEntry &module) {
  return config.ModulesDirectory() + "/" + module.name;
}

// The namespace that files in this directory begin with.
[[nodiscard]] std::string NamespaceIn(const ProjectConfig &config, std::string_view directory) {
  for (const ProjectModuleEntry &module : config.modules) {
    if (directory == ModuleDirectory(config, module)) {
      return "game::" + module.name;
    }
  }
  return "game";
}

void ErrorText(const std::string &message, f32 wrap = 0.0f) {
  if (message.empty()) {
    return;
  }
  ImGui::PushTextWrapPos(wrap);
  ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_PlotLinesHovered), "%s", message.c_str());
  ImGui::PopTextWrapPos();
}
} // namespace

void CodeTools::OpenSettings(SettingsTab tab) {
  settings_open_ = true;
  active_tab_ = tab;
  requested_tab_ = tab;
  SyncProjectDraft();
  SyncEditorDraft();
  if (!detected_editors_) {
    detected_editors_ = DetectInstalledCodeEditors();
  }
}

void CodeTools::OpenNewModule() {
  const ProjectManager &project = *app_.Query<ProjectManager>();
  SetBuf(mod_name_, "gameplay");
  SetBuf(mod_id_, ProjectPackPrefix(project) + ".gameplay");
  mod_id_edited_ = false;
  SetBuf(mod_version_, "0.1.0");
  mod_load_order_ = 0;
  mod_deps_.clear();
  mod_include_component_ = true;
  mod_include_system_ = true;
  mod_open_in_editor_ = app_.Query<CodeEditorService>()->IsConfigured();
  mod_error_.clear();
  open_new_module_ = true;
}

void CodeTools::OpenNewCppFile(std::string_view target_dir) {
  const ProjectConfig &config = app_.Query<ProjectManager>()->Config();
  cpp_template_ = 0u;
  cpp_directory_ = target_dir.empty() ? config.source_dir : std::string(target_dir);
  SetBuf(cpp_stem_, "NewFile");
  SetBuf(cpp_namespace_, NamespaceIn(config, cpp_directory_));
  cpp_open_in_editor_ = app_.Query<CodeEditorService>()->IsConfigured();
  cpp_error_.clear();
  open_new_cpp_ = true;
}

void CodeTools::OpenProjectInEditor() {
  if (!RequireCodeEditor(app_)) {
    return;
  }
  const std::string &root = app_.Query<ProjectManager>()->Root();
  if (const VoidResult opened = app_.Query<CodeEditorService>()->OpenProject(root); !opened) {
    PostError("Cannot open project in code editor", opened.error().message);
  }
}

void CodeTools::InitializeProject() {
  ProjectManager &project = *app_.Query<ProjectManager>();
  const VoidResult initialized = InitializeCodeProject(project, MakeCodeOptions());
  if (!initialized) {
    PostError("Cannot initialize C++ project", initialized.error().message);
    return;
  }
  RefreshAssets();
  PostSuccess("C++ project initialized",
              std::format("Created build and entry files in {}/.", project.Config().source_dir));
}

void CodeTools::SyncProjectDraft() {
  const ProjectManager &project = *app_.Query<ProjectManager>();
  if (synced_project_gen_ == project.Generation() &&
      synced_config_rev_ == project.ConfigRevision()) {
    return;
  }
  synced_project_gen_ = project.Generation();
  synced_config_rev_ = project.ConfigRevision();
  SetDirectoryDrafts(project.Config().asset_dirs);
  SetBuf(source_dir_, project.Config().source_dir);
  dir_error_.clear();
  source_error_.clear();
}

void CodeTools::SetDirectoryDrafts(const AssetDirectories &directories) {
  for (size_t i = 0u; i < kDirectoryRows.size(); ++i) {
    SetBuf(directories_[i], directories.*kDirectoryRows[i].directory);
  }
}

void CodeTools::SyncEditorDraft() {
  if (editor_synced_) {
    return;
  }
  editor_synced_ = true;
  const CodeEditorConfig &cfg = app_.Query<CodeEditorService>()->Config();
  SetBuf(editor_exe_, cfg.executable);
  SetBuf(editor_file_args_, JoinArgsLine(cfg.file_args));
  SetBuf(editor_project_args_, JoinArgsLine(cfg.project_args));
  SetBuf(mosaic_sdk_dir_, cfg.mosaic_sdk_dir);
}

CodeEditorConfig CodeTools::EditorDraft() const {
  return {.executable = editor_exe_.data(),
          .file_args = SplitArgsLine(editor_file_args_.data()),
          .project_args = SplitArgsLine(editor_project_args_.data()),
          .mosaic_sdk_dir = mosaic_sdk_dir_.data()};
}
std::string CodeTools::ResolveSdkPrefix() const {
  const CodeEditorConfig &cfg = app_.Query<CodeEditorService>()->Config();
  if (!cfg.mosaic_sdk_dir.empty()) {
    return cfg.mosaic_sdk_dir;
  }
  if (const auto *paths = app_.Query<EditorPaths>()) {
    std::error_code ec;
    const fs::path candidate =
        (PathFromUtf8<fs::path>(paths->program) / ".." / ".." / ".." / ".sdk").lexically_normal();
    if (fs::is_regular_file(candidate / "lib" / "cmake" / "Mosaic" / "MosaicConfig.cmake", ec)) {
      const auto text = candidate.generic_u8string();
      return std::string(text.begin(), text.end());
    }
  }
  return {};
}

CodeProjectOptions CodeTools::MakeCodeOptions() const {
  return {.sdk_prefix = ResolveSdkPrefix(), .write_gitignore = true};
}

void CodeTools::PostError(const char *title, const std::string &message) const {
  PostNotice(app_, kNotice, NoticeLevel::Error, title, message);
}

void CodeTools::PostSuccess(const char *title, const std::string &message) const {
  PostNotice(app_, kNotice, NoticeLevel::Success, title, message);
}

void CodeTools::RefreshAssets() const {
  if (const auto *hooks = app_.Query<AssetHooks>(); hooks && hooks->refresh_assets) {
    hooks->refresh_assets();
  }
}

void CodeTools::Draw() {
  SyncProjectDraft();
  DrawSettingsWindow();
  DrawNewModuleModal();
  DrawNewCppFileModal();
  DrawRemoveModuleModal();
}

void CodeTools::DrawSettingsWindow() {
  if (!settings_open_) {
    return;
  }
  const ThemeTokens &theme = app_.Query<ThemeService>()->Current();
  const ImVec2 display = ImGui::GetMainViewport()->Size;
  const ImVec2 size(std::min(Px(680.0f), display.x - Px(48.0f)),
                    std::min(Px(540.0f), display.y - Px(72.0f)));
  ImGui::SetNextWindowSize(size, ImGuiCond_FirstUseEver);
  ImGui::SetNextWindowPos(
      {std::floor((display.x - size.x) * 0.5f), std::floor((display.y - size.y) * 0.45f)},
      ImGuiCond_FirstUseEver);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Px(16.0f), Px(14.0f)));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  const bool visible =
      ImGui::Begin("Project & Code Settings###code_settings", nullptr,
                   ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground |
                       ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings);
  ImGui::PopStyleVar(2);
  if (visible) {
    const ImVec2 min = ImGui::GetWindowPos();
    const ImVec2 extent = ImGui::GetWindowSize();
    DrawGlassSurface(*ImGui::GetWindowDrawList(), min, {min.x + extent.x, min.y + extent.y},
                     Px(theme.geometry.viewport_rounding_px), theme);

    const f32 side = ImGui::GetFrameHeight();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(ICON_LC_SETTINGS "  Project & Code Settings");
    ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x - side);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleVarX(ImGuiStyleVar_FramePadding, 0.0f);
    if (ImGui::Button(ICON_LC_X "##close_settings", {side, side})) {
      settings_open_ = false;
    }
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    ImGui::Separator();

    const std::optional<SettingsTab> requested = std::exchange(requested_tab_, std::nullopt);
    if (ImGui::BeginTabBar("##code_tabs")) {
      const auto tab = [&](SettingsTab id, const char *label, void (CodeTools::*draw)()) {
        if (ImGui::BeginTabItem(label, nullptr,
                                requested == id ? ImGuiTabItemFlags_SetSelected
                                                : ImGuiTabItemFlags_None)) {
          active_tab_ = id;
          (this->*draw)();
          ImGui::EndTabItem();
        }
      };
      tab(SettingsTab::AssetDirectories, ICON_LC_FOLDER_OPEN "  Asset Directories",
          &CodeTools::DrawAssetDirsTab);
      tab(SettingsTab::CodeEditor, ICON_LC_FILE_CODE_2 "  Code & Editor",
          &CodeTools::DrawCodeEditorTab);
      tab(SettingsTab::Modules, ICON_LC_BLOCKS "  Modules", &CodeTools::DrawModulesTab);
      ImGui::EndTabBar();
    }
  }
  ImGui::End();
}

void CodeTools::DrawAssetDirsTab() {
  ProjectManager &project = *app_.Query<ProjectManager>();
  if (!project.IsOpen()) {
    ImGui::Dummy({0.0f, Px(8.0f)});
    ImGui::TextDisabled("Open a project to configure its asset directories.");
    return;
  }
  ImGui::Dummy({0.0f, Px(4.0f)});
  ImGui::PushTextWrapPos(0.0f);
  ImGui::TextDisabled("Every created asset is placed inside assets/ using these subdirectories. "
                      "Leave a field empty to save directly in assets/.");
  ImGui::PopTextWrapPos();
  ImGui::Dummy({0.0f, Px(6.0f)});

  const f32 footer = ImGui::GetFrameHeight() + Px(12.0f);
  if (ImGui::BeginChild("##asset_dirs_body", {0.0f, -footer}, ImGuiChildFlags_None,
                        ImGuiWindowFlags_NoBackground)) {
    const auto row = [](const char *label, std::array<char, 128> &buf) {
      ImGui::PushID(label);
      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(label);
      ImGui::TableSetColumnIndex(1);
      ImGui::AlignTextToFramePadding();
      ImGui::TextDisabled("assets/");
      ImGui::SameLine(0.0f, Px(2.0f));
      ImGui::SetNextItemWidth(-ImGui::GetStyle().ItemSpacing.x);
      ImGui::InputText("##directory", buf.data(), buf.size());
      ImGui::TableSetColumnIndex(2);
      ImGui::AlignTextToFramePadding();
      const auto norm = NormalizeAssetSubdir(buf.data());
      if (!norm) {
        ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_PlotLinesHovered), "invalid");
        ImGui::SetItemTooltip("%s", norm.error().message.c_str());
      } else {
        const std::string resolved = norm->empty() ? "assets/" : ("assets/" + *norm + "/");
        ImGui::TextDisabled("%s", resolved.c_str());
      }
      ImGui::PopID();
    };
    if (ImGui::BeginTable("##dirs_table", 3, ImGuiTableFlags_SizingStretchProp)) {
      ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, Px(110.0f));
      ImGui::TableSetupColumn("Subdirectory", ImGuiTableColumnFlags_WidthStretch, 1.0f);
      ImGui::TableSetupColumn("Resolved", ImGuiTableColumnFlags_WidthStretch, 0.9f);
      for (size_t i = 0u; i < kDirectoryRows.size(); ++i) {
        row(kDirectoryRows[i].label, directories_[i]);
      }
      ImGui::EndTable();
    }
    if (!dir_error_.empty()) {
      ImGui::Dummy({0.0f, Px(4.0f)});
      ErrorText(dir_error_);
    }
  }
  ImGui::EndChild();

  ImGui::Separator();
  if (ImGui::Button("Reset Defaults")) {
    SetDirectoryDrafts({});
    dir_error_.clear();
  }
  ImGui::SameLine();
  if (ImGui::Button("Create Folders")) {
    if (const VoidResult made = CreateAssetDirectories(project.Root(), project.Config()); !made) {
      dir_error_ = made.error().message;
    } else {
      dir_error_.clear();
      RefreshAssets();
      PostSuccess("Folders created", "Configured asset and source directories are ready.");
    }
  }
  ImGui::SameLine();
  if (ImGui::Button("Save Directories")) {
    ProjectConfig next = project.Config();
    for (size_t i = 0u; i < kDirectoryRows.size(); ++i) {
      next.asset_dirs.*kDirectoryRows[i].directory = directories_[i].data();
    }
    if (const VoidResult saved = project.SaveConfig(std::move(next)); !saved) {
      dir_error_ = saved.error().message;
    } else {
      SyncProjectDraft();
      PostSuccess("Saved", "Asset directories updated in .editor/project.json.");
    }
  }
}

void CodeTools::DrawCodeEditorTab() {
  auto *dialogs = app_.Query<FileDialogs>();
  auto *code_editor = app_.Query<CodeEditorService>();
  ProjectManager &project = *app_.Query<ProjectManager>();

  const f32 footer = ImGui::GetFrameHeight() + Px(12.0f);
  if (ImGui::BeginChild("##code_editor_body", {0.0f, -footer}, ImGuiChildFlags_None,
                        ImGuiWindowFlags_NoBackground)) {
    ImGui::TextUnformatted("External Code Editor (global)");
    ImGui::TextDisabled("Used when double-clicking C++ files or choosing Open in Code Editor.");
    ImGui::Dummy({0.0f, Px(4.0f)});

    const f32 browse_w = Px(84.0f);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Executable");
    ImGui::SetNextItemWidth(
        std::max(ImGui::GetContentRegionAvail().x - (dialogs ? browse_w + Px(6.0f) : 0.0f), 1.0f));
    ImGui::InputTextWithHint("##ed_exe", "e.g. C:/.../Code.exe", editor_exe_.data(),
                             editor_exe_.size());
    if (dialogs != nullptr) {
      ImGui::SameLine();
      if (ImGui::Button("Browse...##exe", {browse_w, 0.0f})) {
#ifdef _WIN32
        const FileDialogs::Filter filter{.name = "Executable", .extension = "exe"};
#else
        const FileDialogs::Filter filter{.name = "Executable", .extension = ""};
#endif
        if (const auto chosen = dialogs->OpenFile(filter, {}); chosen && !chosen->empty()) {
          SetBuf(editor_exe_, *chosen);
        }
      }
    }

    if (!detected_editors_->empty()) {
      ImGui::Dummy({0.0f, Px(2.0f)});
      ImGui::TextDisabled("Detected:");
      ImGui::SameLine();
      if (ImGui::BeginCombo("##detected_ed", "Pick installed editor...")) {
        for (const DetectedCodeEditor &ed : *detected_editors_) {
          if (ImGui::Selectable(ed.name.c_str())) {
            SetBuf(editor_exe_, ed.executable);
          }
          ImGui::SetItemTooltip("%s", ed.executable.c_str());
        }
        ImGui::EndCombo();
      }
      ImGui::SameLine();
      if (ImGui::Button(ICON_LC_REFRESH_CW "##rescan_ed")) {
        detected_editors_ = DetectInstalledCodeEditors();
      }
      ImGui::SetItemTooltip("Rescan installed editors");
    }

    const std::string def_file = JoinArgsLine(DefaultFileArgsForEditor(editor_exe_.data()));
    const std::string def_proj = JoinArgsLine(DefaultProjectArgsForEditor(editor_exe_.data()));
    ImGui::Dummy({0.0f, Px(4.0f)});
    ImGui::TextUnformatted("File arguments (optional; placeholders: {project} {file} {line})");
    ImGui::SetNextItemWidth(-ImGui::GetStyle().ItemSpacing.x);
    ImGui::InputTextWithHint("##ed_file_args", def_file.c_str(), editor_file_args_.data(),
                             editor_file_args_.size());
    ImGui::TextUnformatted("Project arguments (optional; placeholder: {project})");
    ImGui::SetNextItemWidth(-ImGui::GetStyle().ItemSpacing.x);
    ImGui::InputTextWithHint("##ed_proj_args", def_proj.c_str(), editor_project_args_.data(),
                             editor_project_args_.size());

    ImGui::Dummy({0.0f, Px(4.0f)});
    ImGui::TextUnformatted("Default Mosaic SDK path (optional, for new C++ projects)");
    ImGui::SetNextItemWidth(
        std::max(ImGui::GetContentRegionAvail().x - (dialogs ? browse_w + Px(6.0f) : 0.0f), 1.0f));
    const std::string detected_sdk = ResolveSdkPrefix();
    ImGui::InputTextWithHint(
        "##sdk_dir", detected_sdk.empty() ? "uses MOSAIC_SDK_DIR env" : detected_sdk.c_str(),
        mosaic_sdk_dir_.data(), mosaic_sdk_dir_.size());
    if (dialogs != nullptr) {
      ImGui::SameLine();
      if (ImGui::Button("Browse...##sdk", {browse_w, 0.0f})) {
        if (const auto chosen = dialogs->PickDirectory({}); chosen && !chosen->empty()) {
          SetBuf(mosaic_sdk_dir_, *chosen);
        }
      }
    }

    ImGui::Dummy({0.0f, Px(10.0f)});
    ImGui::Separator();
    ImGui::Dummy({0.0f, Px(6.0f)});

    ImGui::TextUnformatted("Project C++ Source Directory");
    if (!project.IsOpen()) {
      ImGui::TextDisabled("Open a project to configure its C++ source directory.");
    } else {
      ImGui::TextDisabled("Common names: src, source. Modules live under <source>/modules/.");
      ImGui::SetNextItemWidth(Px(220.0f));
      ImGui::InputText("##src_dir", source_dir_.data(), source_dir_.size());
      ImGui::SameLine();
      if (ImGui::Button("Save Source Dir")) {
        ProjectConfig next = project.Config();
        next.source_dir = source_dir_.data();
        if (const VoidResult saved = project.SaveConfig(std::move(next)); !saved) {
          source_error_ = saved.error().message;
        } else {
          SyncProjectDraft();
          PostSuccess("Saved",
                      std::format("Source directory set to '{}/'.", project.Config().source_dir));
        }
      }
      const auto norm = NormalizeSourceDir(source_dir_.data());
      if (norm) {
        ImGui::TextDisabled("Resolved: %s/   Modules: %s/modules/", norm->c_str(), norm->c_str());
      } else {
        ErrorText(norm.error().message);
      }
      ErrorText(source_error_);
    }
  }
  ImGui::EndChild();

  ImGui::Separator();
  if (ImGui::Button("Save Editor Settings")) {
    if (const VoidResult saved = code_editor->SetConfig(EditorDraft()); !saved) {
      PostError("Cannot save code editor settings", saved.error().message);
    } else {
      PostSuccess("Saved", "Code editor settings saved.");
    }
  }
  if (project.IsOpen()) {
    ImGui::SameLine();
    if (ImGui::Button(ICON_LC_EXTERNAL_LINK "  Open Project in Editor")) {
      (void)code_editor->SetConfig(EditorDraft());
      OpenProjectInEditor();
    }
  }
}

void CodeTools::DrawModulesTab() {
  ProjectManager &project = *app_.Query<ProjectManager>();
  if (!project.IsOpen()) {
    ImGui::Dummy({0.0f, Px(8.0f)});
    ImGui::TextDisabled("Open a project to manage its C++ modules.");
    return;
  }

  const CodeProjectStatus status = InspectCodeProject(project);
  const VoidResult graph_ok = ValidateProjectModules(project.Config());
  const ThemeTokens &theme = app_.Query<ThemeService>()->Current();

  ImGui::Dummy({0.0f, Px(4.0f)});
  if (ImGui::Button(ICON_LC_PUZZLE "  New Module...")) {
    OpenNewModule();
  }
  ImGui::SameLine();
  if (ImGui::Button(ICON_LC_FILE_CODE_2 "  New C++ File...")) {
    OpenNewCppFile({});
  }
  ImGui::SameLine();
  if (!status.IsInitialized()) {
    if (ImGui::Button(ICON_LC_WRENCH "  Initialize C++ Project")) {
      InitializeProject();
    }
  } else {
    if (ImGui::Button(ICON_LC_HAMMER "  Build Game")) {
      if (const VoidResult ran = app_.Query<CommandRegistry>()->Run(app_, "game.build"); !ran) {
        PostError("Build cannot start", ran.error().message);
      }
    }
    ImGui::SameLine();
    if (ImGui::Button(ICON_LC_EXTERNAL_LINK "  Open in Editor")) {
      OpenProjectInEditor();
    }
  }

  ImGui::Dummy({0.0f, Px(4.0f)});
  if (graph_ok) {
    ImGui::TextColored(ToImVec4(theme.colors.success), ICON_LC_CHECK "  Module graph valid");
  } else {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(ToImVec4(theme.colors.danger), ICON_LC_TRIANGLE_ALERT "  %s",
                       graph_ok.error().message.c_str());
    ImGui::PopTextWrapPos();
  }
  ImGui::TextDisabled("Source directory: %s/   Modules: %s/", project.Config().source_dir.c_str(),
                      project.Config().ModulesDirectory().c_str());
  ImGui::Separator();

  if (ImGui::BeginChild("##modules_list", {0.0f, 0.0f}, ImGuiChildFlags_None,
                        ImGuiWindowFlags_NoBackground)) {
    const auto &modules = project.Config().modules;
    if (modules.empty()) {
      ImGui::Dummy({0.0f, Px(8.0f)});
      ImGui::TextDisabled("No modules registered yet. Click 'New Module...' to create one.");
    }
    for (size_t i = 0u; i < modules.size(); ++i) {
      const ProjectModuleEntry mod = modules[i];
      ImGui::PushID(static_cast<int>(i));
      bool enabled = mod.enabled;
      if (ImGui::Checkbox("##en", &enabled)) {
        if (const VoidResult res = SetProjectModuleEnabled(project, mod.name, enabled); !res) {
          PostError("Cannot update module", res.error().message);
        } else {
          RefreshAssets();
        }
      }
      ImGui::SameLine();
      ImGui::TextUnformatted(mod.id.c_str());
      ImGui::SameLine();
      ImGui::TextDisabled("v%s  (order %d)", mod.version.c_str(), mod.load_order);

      const std::string directory = ModuleDirectory(project.Config(), mod);
      const auto open_file = [&](const char *ending) {
        if (!RequireCodeEditor(app_)) {
          return;
        }
        if (const VoidResult opened = app_.Query<CodeEditorService>()->OpenVirtualFile(
                project, directory + "/" + mod.name + ending);
            !opened) {
          PostError("Cannot open file", opened.error().message);
        }
      };
      ImGui::Indent(Px(24.0f));
      if (!mod.deps.empty()) {
        std::string deps_text;
        for (const std::string &d : mod.deps) {
          deps_text += (deps_text.empty() ? "" : ", ") + d;
        }
        ImGui::TextDisabled("deps: %s", deps_text.c_str());
      }
      if (ImGui::SmallButton(".cpp")) {
        open_file("_module.cpp");
      }
      ImGui::SameLine();
      if (ImGui::SmallButton(".hpp")) {
        open_file("_module.hpp");
      }
      ImGui::SameLine();
      if (ImGui::SmallButton("+ File")) {
        OpenNewCppFile(directory);
      }
      ImGui::SameLine();
      if (ImGui::SmallButton("Remove")) {
        remove_module_name_ = mod.name;
        remove_module_id_ = mod.id;
        open_remove_module_ = true;
      }
      ImGui::Unindent(Px(24.0f));
      ImGui::Separator();
      ImGui::PopID();
    }
  }
  ImGui::EndChild();
}

void CodeTools::DrawNewModuleModal() {
  if (std::exchange(open_new_module_, false)) {
    ImGui::OpenPopup("New Module");
  }
  if (!ImGui::BeginPopupModal("New Module", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    return;
  }
  ProjectManager &project = *app_.Query<ProjectManager>();
  ImGui::SetNextItemWidth(Px(320.0f));
  if (ImGui::IsWindowAppearing()) {
    ImGui::SetKeyboardFocusHere();
  }
  if (ImGui::InputText("Name##mod_name", mod_name_.data(), mod_name_.size()) && !mod_id_edited_) {
    SetBuf(mod_id_, ProjectPackPrefix(project) + "." + mod_name_.data());
  }
  ImGui::SetNextItemWidth(Px(320.0f));
  if (ImGui::InputText("Module ID##mod_id", mod_id_.data(), mod_id_.size())) {
    mod_id_edited_ = true;
  }
  ImGui::SetNextItemWidth(Px(140.0f));
  ImGui::InputText("Version##mod_ver", mod_version_.data(), mod_version_.size());
  ImGui::SameLine();
  ImGui::SetNextItemWidth(Px(100.0f));
  ImGui::InputInt("Load order", &mod_load_order_);

  const auto &existing = project.Config().modules;
  if (!existing.empty()) {
    ImGui::Dummy({0.0f, Px(4.0f)});
    ImGui::TextDisabled("Dependencies");
    for (const ProjectModuleEntry &module : existing) {
      bool checked = std::ranges::contains(mod_deps_, module.id);
      if (ImGui::Checkbox(module.id.c_str(), &checked)) {
        if (checked) {
          mod_deps_.push_back(module.id);
        } else {
          std::erase(mod_deps_, module.id);
        }
      }
    }
  }

  ImGui::Dummy({0.0f, Px(4.0f)});
  ImGui::Checkbox("Include starter Component (REFLECT)", &mod_include_component_);
  ImGui::Checkbox("Include starter ECS System", &mod_include_system_);
  ImGui::Checkbox("Open in code editor after creation", &mod_open_in_editor_);

  ImGui::Dummy({0.0f, Px(4.0f)});
  const std::string preview_dir = project.Config().ModulesDirectory() + "/" + mod_name_.data();
  ImGui::TextDisabled("Will create:\n  %s/%s_module.hpp\n  %s/%s_module.cpp", preview_dir.c_str(),
                      mod_name_.data(), preview_dir.c_str(), mod_name_.data());
  if (!InspectCodeProject(project).IsInitialized()) {
    ImGui::TextDisabled(
        "Also initializes CMakeLists.txt, CMakePresets.json, game.json, %s/game.cpp",
        project.Config().source_dir.c_str());
  }

  ErrorText(mod_error_, Px(420.0f));
  ImGui::Dummy({0.0f, Px(4.0f)});
  if (ImGui::Button("Create Module")) {
    const CreateModuleRequest req{
        .name = mod_name_.data(),
        .id = mod_id_.data(),
        .version = mod_version_.data(),
        .load_order = mod_load_order_,
        .deps = mod_deps_,
        .include_component = mod_include_component_,
        .include_system = mod_include_system_,
        .initialize_code_project = true,
        .code_options = MakeCodeOptions(),
    };
    const Result<CreatedFilesResult> created = CreateProjectModule(project, req);
    if (!created) {
      mod_error_ = created.error().message;
    } else {
      RefreshAssets();
      PostSuccess("Module created", std::format("Created module '{}' ({}).", req.name, req.id));
      if (mod_open_in_editor_) {
        OpenCreated(*created);
      }
      ImGui::CloseCurrentPopup();
    }
  }
  ImGui::SameLine();
  if (ImGui::Button("Cancel")) {
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

void CodeTools::OpenCreated(const CreatedFilesResult &created) {
  auto *editor = app_.Query<CodeEditorService>();
  if (!editor->IsConfigured()) {
    return;
  }
  const std::string &root = app_.Query<ProjectManager>()->Root();
  if (const VoidResult opened = editor->OpenFile(root, created.disk_paths.front()); !opened) {
    PostError("Cannot open in code editor", opened.error().message);
  }
}

void CodeTools::DrawNewCppFileModal() {
  if (std::exchange(open_new_cpp_, false)) {
    ImGui::OpenPopup("New C++ File");
  }
  if (!ImGui::BeginPopupModal("New C++ File", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    return;
  }
  ProjectManager &project = *app_.Query<ProjectManager>();
  const ProjectConfig &config = project.Config();
  ImGui::SetNextItemWidth(Px(320.0f));
  if (ImGui::BeginCombo("Template", kTemplateLabels[cpp_template_])) {
    for (size_t i = 0u; i < kTemplateLabels.size(); ++i) {
      if (ImGui::Selectable(kTemplateLabels[i], cpp_template_ == i)) {
        cpp_template_ = i;
      }
    }
    ImGui::EndCombo();
  }

  ImGui::SetNextItemWidth(Px(320.0f));
  if (ImGui::BeginCombo("Directory", cpp_directory_.c_str())) {
    std::vector<std::string> directories{config.source_dir};
    for (const ProjectModuleEntry &module : config.modules) {
      directories.push_back(ModuleDirectory(config, module));
    }
    if (!std::ranges::contains(directories, cpp_directory_)) {
      directories.push_back(cpp_directory_);
    }
    for (const std::string &directory : directories) {
      if (ImGui::Selectable(directory.c_str(), directory == cpp_directory_)) {
        cpp_directory_ = directory;
        SetBuf(cpp_namespace_, NamespaceIn(config, directory));
      }
    }
    ImGui::EndCombo();
  }
  ImGui::SetNextItemWidth(Px(320.0f));
  if (ImGui::IsWindowAppearing()) {
    ImGui::SetKeyboardFocusHere();
  }
  const bool enter = ImGui::InputText("File name (no ext)", cpp_stem_.data(), cpp_stem_.size(),
                                      ImGuiInputTextFlags_EnterReturnsTrue);
  ImGui::SetNextItemWidth(Px(320.0f));
  ImGui::InputText("Namespace (optional)", cpp_namespace_.data(), cpp_namespace_.size());
  ImGui::Checkbox("Open in code editor after creation", &cpp_open_in_editor_);

  ErrorText(cpp_error_, Px(420.0f));
  if (ImGui::Button("Create File") || enter) {
    const CreateCppFileRequest req{
        .stem = cpp_stem_.data(),
        .directory = cpp_directory_,
        .namespace_name = cpp_namespace_.data(),
        .tmpl = static_cast<CppFileTemplate>(cpp_template_),
        .initialize_code_project = false,
        .code_options = MakeCodeOptions(),
    };
    const Result<CreatedFilesResult> created = CreateCppFile(project, req);
    if (!created) {
      cpp_error_ = created.error().message;
    } else {
      RefreshAssets();
      PostSuccess("C++ file created", std::format("Created {} file(s) in {}/.",
                                                  created->virtual_paths.size(), req.directory));
      if (cpp_open_in_editor_) {
        OpenCreated(*created);
      }
      ImGui::CloseCurrentPopup();
    }
  }
  ImGui::SameLine();
  if (ImGui::Button("Cancel")) {
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

void CodeTools::DrawRemoveModuleModal() {
  if (std::exchange(open_remove_module_, false)) {
    ImGui::OpenPopup("Remove Module");
  }
  if (!ImGui::BeginPopupModal("Remove Module", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    return;
  }
  ProjectManager &project = *app_.Query<ProjectManager>();
  ImGui::Text("Remove module '%s' (%s)?", remove_module_name_.c_str(), remove_module_id_.c_str());
  ImGui::TextDisabled("Unregistering removes it from .editor/project.json and game_modules.hpp.");
  const bool unregister = ImGui::Button("Unregister Only");
  ImGui::SameLine();
  const bool delete_files = ImGui::Button("Delete Files");
  if (unregister || delete_files) {
    if (const VoidResult res = RemoveProjectModule(project, remove_module_name_, delete_files);
        !res) {
      PostError("Cannot remove module", res.error().message);
    } else {
      RefreshAssets();
    }
    ImGui::CloseCurrentPopup();
  }
  ImGui::SameLine();
  if (ImGui::Button("Cancel")) {
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

} // namespace mosaic::editor
