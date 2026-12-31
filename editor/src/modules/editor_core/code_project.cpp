#include "modules/editor_core/code_project.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <format>
#include <span>
#include <system_error>
#include <utility>

#include <mosaic/base/json.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/modules/semver.hpp>
#include <mosaic/platform/filesystem.hpp>

#include "modules/editor_core/project.hpp"

namespace mosaic::editor {

namespace {

namespace fs = std::filesystem;

[[nodiscard]] Error Invalid(std::string message) {
  return Error{ErrorCategory::InvalidArgument, std::move(message)};
}

[[nodiscard]] fs::path Native(std::string_view utf8) { return PathFromUtf8<fs::path>(utf8); }

[[nodiscard]] std::string Utf8(const fs::path &path) {
  const auto text = path.u8string();
  return std::string(text.begin(), text.end());
}

[[nodiscard]] std::string ForwardSlashes(std::string_view text) {
  std::string out(text);
  std::ranges::replace(out, '\\', '/');
  return out;
}

[[nodiscard]] bool IsFile(const fs::path &path) {
  std::error_code ec;
  return fs::is_regular_file(path, ec);
}

[[nodiscard]] VoidResult WriteAtomic(const fs::path &path, std::string_view text) {
  if (const fs::path parent = path.parent_path(); !parent.empty()) {
    MOSAIC_TRY(platform::fs::CreateDirectories(parent));
  }
  return platform::fs::WriteFileAtomic(path, std::as_bytes(std::span(text)));
}

[[nodiscard]] VoidResult WriteIfMissing(const fs::path &path, std::string_view text) {
  if (IsFile(path)) {
    return {};
  }
  return WriteAtomic(path, text);
}

[[nodiscard]] VoidResult EnsureWritableProject(const ProjectManager &project) {
  if (!project.IsOpen() || project.Packs().empty()) {
    return std::unexpected(Invalid("no project is open"));
  }
  if (project.Packs().front().is_zip) {
    return std::unexpected(Invalid("project base pack is a read-only .zip archive"));
  }
  return {};
}

[[nodiscard]] bool IsCppKeyword(std::string_view word) noexcept {
  constexpr std::array<std::string_view, 27> kReserved{
      "alignas", "alignof", "auto",     "bool",    "break",     "case", "char",
      "class",   "const",   "default",  "delete",  "double",    "enum", "float",
      "for",     "if",      "int",      "module",  "namespace", "new",  "operator",
      "return",  "struct",  "template", "typedef", "using",     "void",
  };
  return std::ranges::contains(kReserved, word);
}

[[nodiscard]] Result<std::string> NormalizeProjectDir(std::string_view input) {
  std::string path = ForwardSlashes(input);
  while (!path.empty() && std::isspace(static_cast<unsigned char>(path.front()))) {
    path.erase(path.begin());
  }
  while (!path.empty() &&
         (std::isspace(static_cast<unsigned char>(path.back())) || path.back() == '/')) {
    path.pop_back();
  }
  if (path.empty() || path.starts_with('/') || path.find(':') != std::string::npos ||
      path.find('\0') != std::string::npos) {
    return std::unexpected(Invalid("directory must be a relative path inside the project"));
  }
  size_t pos = 0u;
  while (pos < path.size()) {
    const size_t slash = path.find('/', pos);
    const std::string_view seg = slash == std::string_view::npos
                                     ? std::string_view(path).substr(pos)
                                     : std::string_view(path).substr(pos, slash - pos);
    if (seg.empty() || seg == "." || seg == ".." || seg.starts_with('.')) {
      return std::unexpected(Invalid("invalid directory segment in '" + path + "'"));
    }
    if (slash == std::string_view::npos) {
      break;
    }
    pos = slash + 1u;
  }
  return path;
}

[[nodiscard]] std::string MakeCMakeLists(std::string_view source_dir) {
  return std::format(
      "cmake_minimum_required(VERSION 3.25)\n"
      "project(mosaic_game LANGUAGES C CXX)\n"
      "\n"
      "if(CMAKE_SOURCE_DIR STREQUAL CMAKE_BINARY_DIR)\n"
      "  message(FATAL_ERROR \"In-source builds are not supported. Use -B build/dev.\")\n"
      "endif()\n"
      "\n"
      "find_package(Mosaic 0.3 CONFIG REQUIRED)\n"
      "\n"
      "file(GLOB_RECURSE GAME_SOURCES CONFIGURE_DEPENDS\n"
      "  \"${{CMAKE_CURRENT_SOURCE_DIR}}/{}/*.cpp\")\n"
      "\n"
      "add_library(game MODULE ${{GAME_SOURCES}})\n"
      "set_target_properties(game PROPERTIES PREFIX \"\"\n"
      "  SUFFIX \"${{CMAKE_SHARED_LIBRARY_SUFFIX}}\")\n"
      "target_include_directories(game PRIVATE \"${{CMAKE_CURRENT_SOURCE_DIR}}/{}\")\n"
      "target_compile_features(game PRIVATE cxx_std_23)\n"
      "target_compile_options(game PRIVATE\n"
      "  $<$<CXX_COMPILER_ID:MSVC>:/EHs-c- /GR->\n"
      "  $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-fno-exceptions -fno-rtti>\n"
      ")\n"
      "target_link_libraries(game PRIVATE\n"
      "  mosaic::app\n"
      "  mosaic::ecs\n"
      "  mosaic::modules\n"
      "  mosaic::platform\n"
      "  mosaic::serialize\n"
      "  mosaic::physics\n"
      "  mosaic::audio\n"
      "  mosaic::animation\n"
      "  mosaic::anim_physics\n"
      "  mosaic::ai\n"
      "  mosaic::input\n"
      "  mosaic::ui\n"
      "  mosaic::gfx_3d\n"
      ")\n"
      "\n"
      "# The project as a program of its own, without the editor. Not part of the usual build:\n"
      "#   cmake --build --preset dev --target standalone\n"
      "# makes standalone/ in the build directory, to try it. After that,\n"
      "#   cmake --install build/dev --prefix dist\n"
      "# writes a folder that runs on another computer.\n"
      "if(TARGET mosaic::standalone)\n"
      "  add_executable(standalone EXCLUDE_FROM_ALL ${{GAME_SOURCES}} standalone/main.cpp)\n"
      "  set_target_properties(standalone PROPERTIES\n"
      "    RUNTIME_OUTPUT_DIRECTORY \"${{CMAKE_CURRENT_BINARY_DIR}}/standalone\")\n"
      "  target_include_directories(standalone PRIVATE \"${{CMAKE_CURRENT_SOURCE_DIR}}/{}\")\n"
      "  target_compile_features(standalone PRIVATE cxx_std_23)\n"
      "  target_compile_options(standalone PRIVATE $<TARGET_PROPERTY:game,COMPILE_OPTIONS>)\n"
      "  target_link_libraries(standalone PRIVATE\n"
      "    $<TARGET_PROPERTY:game,LINK_LIBRARIES> mosaic::standalone)\n"
      "  mosaic_add_game_content(standalone PROJECT \"${{CMAKE_CURRENT_SOURCE_DIR}}\")\n"
      "endif()\n",
      source_dir, source_dir, source_dir);
}

// The editor loads only a library whose compiler and build type match its own.
[[nodiscard]] std::string MakeCMakePresets(std::string_view sdk_prefix) {
  std::string prefix_path = "$env{MOSAIC_SDK_DIR}";
  if (!sdk_prefix.empty()) {
    prefix_path += ";" + ForwardSlashes(sdk_prefix);
  }
  JsonValue cache = JsonValue::Object();
  (void)cache.Set("CMAKE_C_COMPILER", JsonValue(EDITOR_C_COMPILER));
  (void)cache.Set("CMAKE_CXX_COMPILER", JsonValue(EDITOR_CXX_COMPILER));
  (void)cache.Set("CMAKE_BUILD_TYPE", JsonValue(EDITOR_BUILD_TYPE));
  (void)cache.Set("CMAKE_PREFIX_PATH", JsonValue(std::string_view(prefix_path)));

  JsonValue cfg = JsonValue::Object();
  (void)cfg.Set("name", JsonValue("dev"));
  (void)cfg.Set("displayName", JsonValue("The editor's compiler and build type"));
  (void)cfg.Set("generator", JsonValue("Ninja"));
  (void)cfg.Set("binaryDir", JsonValue("${sourceDir}/build/dev"));
  (void)cfg.Set("cacheVariables", std::move(cache));

  JsonValue cfgs = JsonValue::Array();
  (void)cfgs.Push(std::move(cfg));

  JsonValue build = JsonValue::Object();
  (void)build.Set("name", JsonValue("dev"));
  (void)build.Set("configurePreset", JsonValue("dev"));
  (void)build.Set("jobs", JsonValue(2));

  JsonValue builds = JsonValue::Array();
  (void)builds.Push(std::move(build));

  JsonValue min_ver = JsonValue::Object();
  (void)min_ver.Set("major", JsonValue(3));
  (void)min_ver.Set("minor", JsonValue(25));
  (void)min_ver.Set("patch", JsonValue(0));

  JsonValue root = JsonValue::Object();
  (void)root.Set("version", JsonValue(6));
  (void)root.Set("cmakeMinimumRequired", std::move(min_ver));
  (void)root.Set("configurePresets", std::move(cfgs));
  (void)root.Set("buildPresets", std::move(builds));
  return root.Dump(2) + "\n";
}

constexpr std::string_view kGameJson = R"({
  "library": "build/dev/game",
  "build": [
    ["cmake", "--preset", "dev"],
    ["cmake", "--build", "--preset", "dev"]
  ]
}
)";

[[nodiscard]] std::string MakeGameEntryCpp() {
  return R"(#include <string>
#include <string_view>
#include <vector>

#include <mosaic/app/app.hpp>
#include <mosaic/modules/hot_reload.hpp>
#include <mosaic/modules/module.hpp>

#include "game_modules.hpp"

namespace {

mosaic::VoidResult OnLoad(mosaic::App &app, std::string_view) {
  const std::vector<mosaic::ModuleDesc> catalog = game::CollectProjectModules();
  if (catalog.empty()) {
    return {};
  }
  std::vector<std::string_view> roots;
  roots.reserve(catalog.size());
  for (const mosaic::ModuleDesc &mod : catalog) {
    roots.push_back(mod.id);
  }
  MOSAIC_TRY_ASSIGN(const mosaic::ActivationPlan plan,
                   mosaic::ResolveModuleGraph(catalog, roots, mosaic::kHostApiVersion));

  // Activate directly in the hot-reload ModuleScope so BindEcsHotReload tracks every component
  // and system under one module id across reloads.
  std::vector<const mosaic::ModuleDesc *> activated;
  activated.reserve(plan.order.size());
  for (const mosaic::ModuleDesc *mod : plan.order) {
    if (mod->activate != nullptr) {
      if (mosaic::VoidResult res = mod->activate(app); !res) {
        for (auto it = activated.rbegin(); it != activated.rend(); ++it) {
          if ((*it)->deactivate != nullptr) {
            (void)(*it)->deactivate(app);
          }
        }
        return res;
      }
    }
    activated.push_back(mod);
  }
  return {};
}

mosaic::Result<std::string> OnUnload(mosaic::App &app) {
  const std::vector<mosaic::ModuleDesc> catalog = game::CollectProjectModules();
  if (catalog.empty()) {
    return std::string("ok");
  }
  std::vector<std::string_view> roots;
  roots.reserve(catalog.size());
  for (const mosaic::ModuleDesc &mod : catalog) {
    roots.push_back(mod.id);
  }
  if (const auto plan = mosaic::ResolveModuleGraph(catalog, roots, mosaic::kHostApiVersion)) {
    for (const mosaic::ModuleDesc *mod : plan->ShutdownOrder()) {
      if (mod->deactivate != nullptr) {
        (void)mod->deactivate(app);
      }
    }
  }
  return std::string("ok");
}

u32 Revision() noexcept { return 1u; }

} // namespace

extern "C" MOSAIC_HOT_RELOAD_EXPORT mosaic::HotReloadEntry mosaic_hot_reload_query() noexcept {
  return {.abi_hash = mosaic::kToolchainAbiHash,
          .get_revision = &Revision,
          .on_load = &OnLoad,
          .on_unload = &OnUnload};
}
)";
}

[[nodiscard]] std::string MakeStandaloneMain(std::string_view title) {
  return std::format(R"(#include <array>
#include <vector>

#include <mosaic/ai/module.hpp>
#include <mosaic/anim_physics/module.hpp>
#include <mosaic/animation/module.hpp>
#include <mosaic/audio/module.hpp>
#include <mosaic/input/module.hpp>
#include <mosaic/physics/module.hpp>
#include <mosaic/standalone/standalone.hpp>
#include <mosaic/ui/module.hpp>

#include "game_modules.hpp"

int main(int argc, char **argv) {{
  // The same as in the editor.
  const std::array engine{{mosaic::animation::MakeAnimationModuleDesc(),
                          mosaic::ai::MakeAiModuleDesc(),
                          mosaic::physics::MakePhysicsModuleDesc(),
                          mosaic::anim_physics::MakeAnimPhysicsModuleDesc(),
                          mosaic::audio::MakeAudioModuleDesc(),
                          mosaic::input::MakeInputModuleDesc(),
                          mosaic::ui::MakeUiModuleDesc()}};
  const std::vector<mosaic::ModuleDesc> modules = game::CollectProjectModules();
  return mosaic::standalone::Run({{.title = {},
                                  .startup_scene = game::kStartupScene,
                                  .engine_modules = engine,
                                  .modules = modules}},
                                 argc, argv);
}}
)",
                     JsonValue(title).Dump());
}

[[nodiscard]] std::string MakeModulesHeader(const ProjectConfig &config) {
  std::string out = "// Auto-generated by Mosaic Editor. Do not edit by hand.\n"
                    "#pragma once\n\n"
                    "#include <vector>\n\n"
                    "#include <mosaic/modules/module.hpp>\n\n";
  for (const ProjectModuleEntry &entry : config.modules) {
    if (entry.enabled) {
      out += std::format("#include \"modules/{}/{}_module.hpp\"\n", entry.name, entry.name);
    }
  }
  out += std::format("\nnamespace game {{\n\n"
                     "/// What the project begins with outside of the editor; empty for none.\n"
                     "inline constexpr const char *kStartupScene = {};\n",
                     JsonValue(std::string_view(config.startup_scene)).Dump());
  out += "\n"
         "[[nodiscard]] inline std::vector<mosaic::ModuleDesc> CollectProjectModules() {\n"
         "  return {\n";
  for (const ProjectModuleEntry &entry : config.modules) {
    if (entry.enabled) {
      out += std::format("      game::{}::Make{}ModuleDesc(),\n", entry.name,
                         ToPascalCase(entry.name));
    }
  }
  out += "  };\n"
         "}\n\n"
         "} // namespace game\n";
  return out;
}

[[nodiscard]] std::string MakeModuleHeader(const CreateModuleRequest &req) {
  const std::string pascal = ToPascalCase(req.name);
  std::string out = "#pragma once\n\n";
  out += "#include <mosaic/base/defines.hpp>\n";
  if (req.include_component) {
    out += "#include <mosaic/base/reflect.hpp>\n";
  }
  out += "#include <mosaic/modules/module.hpp>\n\n";
  out += std::format("namespace game::{} {{\n\n", req.name);
  if (req.include_component) {
    out += std::format("struct {}State {{\n"
                       "  bool active = true;\n"
                       "  f32 rate = 1.0f;\n"
                       "}};\n\n",
                       pascal);
  }
  out += std::format("[[nodiscard]] mosaic::ModuleDesc Make{}ModuleDesc();\n\n"
                     "}} // namespace game::{}\n",
                     pascal, req.name);
  if (req.include_component) {
    out += std::format("\nMOSAIC_REFLECT_BEGIN(game::{}::{}State)\n"
                       "  MOSAIC_REFLECT_FIELD(active)\n"
                       "  MOSAIC_REFLECT_FIELD(rate)\n"
                       "MOSAIC_REFLECT_END()\n",
                       req.name, pascal);
  }
  return out;
}

[[nodiscard]] std::string MakeModuleSource(const CreateModuleRequest &req, const SemVer &version) {
  const std::string pascal = ToPascalCase(req.name);
  std::string out = std::format("#include \"modules/{}/{}_module.hpp\"\n\n", req.name, req.name);
  if (req.include_system) {
    out += "#include <memory>\n\n";
  }
  out += "#include <mosaic/app/app.hpp>\n";
  if (req.include_system) {
    out += "#include <mosaic/ecs/ecs_runtime.hpp>\n";
  }
  if (req.include_component) {
    out += "#include <mosaic/serialize/type_registry.hpp>\n";
  }
  out += std::format("\nnamespace game::{} {{\n\nnamespace {{\n", req.name);

  if (req.include_system) {
    out += std::format("\nstruct {}System final : mosaic::ecs::System {{\n"
                       "  mosaic::ecs::SystemDescription Describe() const override {{\n"
                       "    return {{.name = \"{}.update\"",
                       pascal, req.id);
    if (req.include_component) {
      out += std::format(",\n            .writes = mosaic::ecs::ComponentIds<{}State>()", pascal);
    }
    out += "};\n  }\n\n"
           "  void Execute(mosaic::ecs::SystemContext &context) override {\n";
    if (req.include_component) {
      out += std::format("    for (auto [entity, state] : context.world->View<{}State>()) {{\n"
                         "      (void)entity;\n"
                         "      (void)state;\n"
                         "    }}\n",
                         pascal);
    } else {
      out += "    (void)context;\n";
    }
    out += "  }\n};\n";
  }

  out += "\nmosaic::VoidResult Activate(mosaic::App &app) {\n";
  if (req.include_component) {
    out += std::format("  if (auto *types = app.Query<mosaic::serialize::TypeRegistry>()) {{\n"
                       "    MOSAIC_TRY(types->Register<{}State>(\"{}.state\", \"{} State\", "
                       "\"Game\"));\n"
                       "  }}\n",
                       pascal, req.id, pascal);
  }
  if (req.include_system) {
    out += std::format("  if (auto *runtime = app.Query<mosaic::ecs::EcsRuntime>()) {{\n"
                       "    MOSAIC_TRY(runtime->RegisterSystem(std::make_unique<{}System>()));\n"
                       "  }}\n",
                       pascal);
  }
  if (!req.include_component && !req.include_system) {
    out += "  (void)app;\n";
  }
  out += "  return {};\n}\n\n"
         "mosaic::VoidResult Deactivate(mosaic::App &app) {\n"
         "  // Release non-ECS resources here. BindEcsHotReload owns component/system teardown\n"
         "  // so component values survive hot reloads.\n"
         "  (void)app;\n"
         "  return {};\n}\n\n"
         "} // namespace\n\n";

  out += std::format("mosaic::ModuleDesc Make{}ModuleDesc() {{\n"
                     "  return {{.id = \"{}\",\n"
                     "          .version = {{{}, {}, {}}},\n"
                     "          .host_api = mosaic::HostApiRange(),\n",
                     pascal, req.id, version.major, version.minor, version.patch);
  if (!req.deps.empty()) {
    out += "          .deps = {";
    for (size_t i = 0u; i < req.deps.size(); ++i) {
      if (i > 0u) {
        out += ", ";
      }
      out += std::format("{{.id = \"{}\"}}", req.deps[i]);
    }
    out += "},\n";
  }
  out += std::format("          .load_order = {},\n"
                     "          .activate = &Activate,\n"
                     "          .deactivate = &Deactivate}};\n"
                     "}}\n\n"
                     "}} // namespace game::{}\n",
                     req.load_order, req.name);
  return out;
}

[[nodiscard]] std::string OpenNamespace(std::string_view ns) {
  return ns.empty() ? std::string{} : std::format("namespace {} {{\n\n", ns);
}

[[nodiscard]] std::string CloseNamespace(std::string_view ns) {
  return ns.empty() ? std::string{} : std::format("\n}} // namespace {}\n", ns);
}

} // namespace

VoidResult ValidateModuleName(std::string_view name) {
  if (name.empty() || !(name.front() >= 'a' && name.front() <= 'z')) {
    return std::unexpected(Invalid("module name must start with a lowercase letter"));
  }
  for (const char c : name) {
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
      return std::unexpected(
          Invalid("module name may only contain lowercase letters, digits, and '_'"));
    }
  }
  if (IsCppKeyword(name)) {
    return std::unexpected(Invalid("module name cannot be a C++ keyword"));
  }
  return {};
}

VoidResult ValidateModuleId(std::string_view id) {
  if (id.empty()) {
    return std::unexpected(Invalid("module id cannot be empty"));
  }
  size_t pos = 0u;
  while (pos <= id.size()) {
    const size_t dot = id.find('.', pos);
    const std::string_view seg =
        dot == std::string_view::npos ? id.substr(pos) : id.substr(pos, dot - pos);
    if (seg.empty() || !(seg.front() >= 'a' && seg.front() <= 'z')) {
      return std::unexpected(
          Invalid("module id segments must start with a lowercase letter (e.g. 'game.combat')"));
    }
    for (const char c : seg) {
      if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
        return std::unexpected(
            Invalid("module id may only contain lowercase letters, digits, '_' and '.'"));
      }
    }
    if (dot == std::string_view::npos) {
      break;
    }
    pos = dot + 1u;
  }
  return {};
}

VoidResult ValidateCppStem(std::string_view stem) {
  if (stem.empty()) {
    return std::unexpected(Invalid("file name cannot be empty"));
  }
  const unsigned char first = static_cast<unsigned char>(stem.front());
  if (!(std::isalpha(first) || first == '_')) {
    return std::unexpected(Invalid("file name must start with a letter or '_'"));
  }
  for (const char ch : stem) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (!(std::isalnum(c) || c == '_')) {
      return std::unexpected(Invalid("file name may only contain ASCII letters, digits, and '_'"));
    }
  }
  return {};
}

std::string ToPascalCase(std::string_view snake) {
  std::string out;
  bool cap = true;
  for (const char c : snake) {
    if (c == '_' || c == '-' || c == '.') {
      cap = true;
      continue;
    }
    out.push_back(cap ? static_cast<char>(std::toupper(static_cast<unsigned char>(c))) : c);
    cap = false;
  }
  return out;
}

CodeProjectStatus InspectCodeProject(const ProjectManager &project) {
  CodeProjectStatus status{};
  if (!project.IsOpen()) {
    return status;
  }
  const fs::path root = Native(project.Root());
  const fs::path src = root / Native(project.Config().source_dir);
  status.has_cmake = IsFile(root / "CMakeLists.txt");
  status.has_presets = IsFile(root / "CMakePresets.json");
  status.has_game_json = IsFile(root / "game.json");
  status.has_game_entry = IsFile(src / "game.cpp");
  status.has_modules_header = IsFile(src / "game_modules.hpp");
  return status;
}

VoidResult InitializeCodeProject(ProjectManager &project, const CodeProjectOptions &opts) {
  MOSAIC_TRY(EnsureWritableProject(project));
  const fs::path root = Native(project.Root());
  const std::string &source_dir = project.Config().source_dir;
  const fs::path src = root / Native(source_dir);
  MOSAIC_TRY(platform::fs::CreateDirectories(src));
  MOSAIC_TRY(platform::fs::CreateDirectories(src / "modules"));
  MOSAIC_TRY(WriteIfMissing(root / "CMakeLists.txt", MakeCMakeLists(source_dir)));
  MOSAIC_TRY(WriteIfMissing(root / "CMakePresets.json", MakeCMakePresets(opts.sdk_prefix)));
  MOSAIC_TRY(WriteIfMissing(root / "game.json", kGameJson));
  if (opts.write_gitignore) {
    MOSAIC_TRY(WriteIfMissing(root / ".gitignore", "build/\nCMakeUserPresets.json\n*.hot.*\n"));
  }
  // An older one may lack what main.cpp uses.
  MOSAIC_TRY(SyncGameModulesHeader(project));
  MOSAIC_TRY(WriteIfMissing(src / "game.cpp", MakeGameEntryCpp()));
  MOSAIC_TRY(WriteIfMissing(root / "standalone" / "main.cpp",
                            MakeStandaloneMain(project.Packs().front().manifest.id)));
  return {};
}

VoidResult SyncGameModulesHeader(const ProjectManager &project) {
  MOSAIC_TRY(EnsureWritableProject(project));
  const fs::path header =
      Native(project.Root()) / Native(project.Config().source_dir) / "game_modules.hpp";
  return WriteAtomic(header, MakeModulesHeader(project.Config()));
}

Result<CreatedFilesResult> CreateProjectModule(ProjectManager &project,
                                               const CreateModuleRequest &req) {
  MOSAIC_TRY(EnsureWritableProject(project));
  MOSAIC_TRY(ValidateModuleName(req.name));
  const std::string mod_id = req.id.empty() ? ("game." + req.name) : req.id;
  MOSAIC_TRY(ValidateModuleId(mod_id));
  MOSAIC_TRY_ASSIGN(const SemVer version, ParseSemVer(req.version));

  ProjectConfig next = project.Config();
  for (const ProjectModuleEntry &existing : next.modules) {
    if (existing.name == req.name) {
      return std::unexpected(Invalid("a module named '" + req.name + "' already exists"));
    }
    if (existing.id == mod_id) {
      return std::unexpected(Invalid("a module with id '" + mod_id + "' already exists"));
    }
  }
  CreateModuleRequest resolved = req;
  resolved.id = mod_id;

  const std::string mod_vdir = next.ModulesDirectory() + "/" + req.name;
  const fs::path mod_dir = Native(project.Root()) / Native(mod_vdir);
  std::error_code ec;
  if (fs::exists(mod_dir, ec)) {
    return std::unexpected(Invalid("directory '" + mod_vdir + "' already exists"));
  }

  next.modules.push_back({.name = req.name,
                          .id = mod_id,
                          .version = req.version,
                          .load_order = req.load_order,
                          .deps = req.deps,
                          .enabled = true});
  MOSAIC_TRY(ValidateProjectModules(next));

  if (req.initialize_code_project) {
    MOSAIC_TRY(InitializeCodeProject(project, req.code_options));
  }

  const std::string hpp_vpath = mod_vdir + "/" + req.name + "_module.hpp";
  const std::string cpp_vpath = mod_vdir + "/" + req.name + "_module.cpp";
  const fs::path hpp_disk = Native(project.Root()) / Native(hpp_vpath);
  const fs::path cpp_disk = Native(project.Root()) / Native(cpp_vpath);

  MOSAIC_TRY(WriteAtomic(hpp_disk, MakeModuleHeader(resolved)));
  MOSAIC_TRY(WriteAtomic(cpp_disk, MakeModuleSource(resolved, version)));
  MOSAIC_TRY(project.SaveConfig(std::move(next)));
  MOSAIC_TRY(SyncGameModulesHeader(project));

  return CreatedFilesResult{.virtual_paths = {cpp_vpath, hpp_vpath},
                            .disk_paths = {Utf8(cpp_disk), Utf8(hpp_disk)}};
}

std::string ProjectVirtualPath(const ProjectManager &project, std::string_view disk) {
  if (disk.empty() || !EnsureWritableProject(project)) {
    return {};
  }
  const std::string path =
      ForwardSlashes(Utf8(Native(disk).lexically_relative(Native(project.Root()))));
  if (path.empty() || path == "." || path.starts_with("..") || path.starts_with("mods/")) {
    return {};
  }
  const std::string prefix = project.Packs().front().manifest.mount_prefix;
  return prefix.empty() ? path : prefix + "/" + path;
}

VoidResult SetStartupScene(ProjectManager &project, std::string_view virtual_path) {
  MOSAIC_TRY(EnsureWritableProject(project));
  ProjectConfig next = project.Config();
  next.startup_scene = virtual_path;
  MOSAIC_TRY(project.SaveConfig(std::move(next)));
  return InspectCodeProject(project).has_modules_header ? SyncGameModulesHeader(project)
                                                        : VoidResult{};
}

VoidResult SetProjectModuleEnabled(ProjectManager &project, std::string_view name, bool enabled) {
  MOSAIC_TRY(EnsureWritableProject(project));
  ProjectConfig next = project.Config();
  const auto it = std::ranges::find(next.modules, name, &ProjectModuleEntry::name);
  if (it == next.modules.end()) {
    return std::unexpected(
        Error{ErrorCategory::FileNotFound, "module '" + std::string(name) + "' not found"});
  }
  it->enabled = enabled;
  MOSAIC_TRY(ValidateProjectModules(next));
  MOSAIC_TRY(project.SaveConfig(std::move(next)));
  return SyncGameModulesHeader(project);
}

VoidResult RemoveProjectModule(ProjectManager &project, std::string_view name, bool delete_files) {
  MOSAIC_TRY(EnsureWritableProject(project));
  ProjectConfig next = project.Config();
  const auto it = std::ranges::find(next.modules, name, &ProjectModuleEntry::name);
  if (it == next.modules.end()) {
    return std::unexpected(
        Error{ErrorCategory::FileNotFound, "module '" + std::string(name) + "' not found"});
  }
  const std::string removed_id = it->id;
  const std::string mod_vdir = next.ModulesDirectory() + "/" + it->name;
  next.modules.erase(it);
  for (ProjectModuleEntry &other : next.modules) {
    if (other.enabled && std::ranges::contains(other.deps, removed_id)) {
      return std::unexpected(
          Invalid("module '" + other.id + "' still depends on '" + removed_id + "'"));
    }
  }
  MOSAIC_TRY(project.SaveConfig(std::move(next)));
  MOSAIC_TRY(SyncGameModulesHeader(project));
  if (delete_files) {
    std::error_code ec;
    fs::remove_all(Native(project.Root()) / Native(mod_vdir), ec);
    if (ec) {
      return std::unexpected(
          Error{ErrorCategory::IoFailure, "cannot remove '" + mod_vdir + "': " + ec.message()});
    }
  }
  return {};
}

Result<CreatedFilesResult> CreateCppFile(ProjectManager &project, const CreateCppFileRequest &req) {
  MOSAIC_TRY(EnsureWritableProject(project));
  MOSAIC_TRY(ValidateCppStem(req.stem));
  const std::string dir_input = req.directory.empty() ? project.Config().source_dir : req.directory;
  MOSAIC_TRY_ASSIGN(const std::string vdir, NormalizeProjectDir(dir_input));

  if (req.initialize_code_project) {
    MOSAIC_TRY(InitializeCodeProject(project, req.code_options));
  }

  const bool wants_hpp =
      req.tmpl == CppFileTemplate::SourceAndHeader || req.tmpl == CppFileTemplate::HeaderOnly ||
      req.tmpl == CppFileTemplate::ComponentHeader || req.tmpl == CppFileTemplate::SystemPair;
  const bool wants_cpp = req.tmpl == CppFileTemplate::SourceAndHeader ||
                         req.tmpl == CppFileTemplate::SourceOnly ||
                         req.tmpl == CppFileTemplate::SystemPair;

  const std::string hpp_vpath = vdir + "/" + req.stem + ".hpp";
  const std::string cpp_vpath = vdir + "/" + req.stem + ".cpp";
  const fs::path hpp_disk = Native(project.Root()) / Native(hpp_vpath);
  const fs::path cpp_disk = Native(project.Root()) / Native(cpp_vpath);

  if (wants_hpp && IsFile(hpp_disk)) {
    return std::unexpected(Invalid("'" + hpp_vpath + "' already exists"));
  }
  if (wants_cpp && IsFile(cpp_disk)) {
    return std::unexpected(Invalid("'" + cpp_vpath + "' already exists"));
  }

  // Compute include path relative to <source_dir>/ when possible.
  std::string include_path = hpp_vpath;
  const std::string src_prefix = project.Config().source_dir + "/";
  if (include_path.starts_with(src_prefix)) {
    include_path.erase(0u, src_prefix.size());
  }

  const std::string type_name = ToPascalCase(req.stem);
  const std::string ns = req.namespace_name;
  const std::string qualified_type = ns.empty() ? type_name : (ns + "::" + type_name);

  CreatedFilesResult created{};
  if (wants_hpp) {
    std::string hpp = "#pragma once\n\n";
    if (req.tmpl == CppFileTemplate::ComponentHeader) {
      hpp += "#include <mosaic/base/defines.hpp>\n"
             "#include <mosaic/base/reflect.hpp>\n\n";
      hpp += OpenNamespace(ns);
      hpp += std::format("struct {} {{\n"
                         "  f32 value = 0.0f;\n"
                         "}};\n",
                         type_name);
      hpp += CloseNamespace(ns);
      hpp += std::format("\nMOSAIC_REFLECT_BEGIN({})\n"
                         "  MOSAIC_REFLECT_FIELD(value)\n"
                         "MOSAIC_REFLECT_END()\n",
                         qualified_type);
    } else if (req.tmpl == CppFileTemplate::SystemPair) {
      hpp += "#include <mosaic/ecs/system.hpp>\n\n";
      hpp += OpenNamespace(ns);
      hpp += std::format("class {} final : public mosaic::ecs::System {{\n"
                         "public:\n"
                         "  mosaic::ecs::SystemDescription Describe() const override;\n"
                         "  void Execute(mosaic::ecs::SystemContext &context) override;\n"
                         "}};\n",
                         type_name);
      hpp += CloseNamespace(ns);
    } else {
      hpp += OpenNamespace(ns);
      hpp += std::format("class {} {{\n"
                         "public:\n"
                         "  {}() = default;\n"
                         "}};\n",
                         type_name, type_name);
      hpp += CloseNamespace(ns);
    }
    MOSAIC_TRY(WriteAtomic(hpp_disk, hpp));
    created.virtual_paths.push_back(hpp_vpath);
    created.disk_paths.push_back(Utf8(hpp_disk));
  }

  if (wants_cpp) {
    std::string cpp;
    if (wants_hpp) {
      cpp += std::format("#include \"{}\"\n\n", include_path);
    }
    if (req.tmpl == CppFileTemplate::SystemPair) {
      cpp += OpenNamespace(ns);
      cpp += std::format("mosaic::ecs::SystemDescription {}::Describe() const {{\n"
                         "  return {{.name = \"{}\"}};\n"
                         "}}\n\n"
                         "void {}::Execute(mosaic::ecs::SystemContext &context) {{\n"
                         "  (void)context;\n"
                         "}}\n",
                         type_name, req.stem, type_name);
      cpp += CloseNamespace(ns);
    } else {
      cpp += OpenNamespace(ns);
      cpp += "// Implementation\n";
      cpp += CloseNamespace(ns);
    }
    MOSAIC_TRY(WriteAtomic(cpp_disk, cpp));
    created.virtual_paths.push_back(cpp_vpath);
    created.disk_paths.push_back(Utf8(cpp_disk));
  }

  // Return .cpp first when both exist so callers opening the primary file land in source.
  if (created.virtual_paths.size() == 2u) {
    std::swap(created.virtual_paths[0], created.virtual_paths[1]);
    std::swap(created.disk_paths[0], created.disk_paths[1]);
  }
  return created;
}

} // namespace mosaic::editor
