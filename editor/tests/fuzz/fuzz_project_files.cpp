#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "fuzz_mutator.hpp"
#include "fuzz_temp_file.hpp"
#include "modules/editor_core/code_editor.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_core/project_config.hpp"
#include "modules/editor_play/game_library.hpp"
#include "modules/editor_shell/user_state.hpp"

namespace {

using namespace mosaic::editor;

/* The files that come with a project, and those the editor keeps for its user. */
void FuzzProjectFile(std::span<const std::uint8_t> bytes) {
  const std::string_view text(reinterpret_cast<const char *>(bytes.data()), bytes.size());
  (void)ParseGameFile(text);

  static const mosaic::fuzz::TempDir project;
  const std::string file = project.Write(ProjectConfig::kConfigPath, bytes).string();
  if (const auto config = LoadProjectConfig(project.Path().string()))
    (void)ValidateProjectModules(*config);
  (void)LoadCodeEditorConfig(file);
  (void)LoadUserState(file);
  (void)ProjectManager::LoadRecent(file);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  FuzzProjectFile(std::span<const std::uint8_t>(data, size));
#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
  mosaic::fuzz::RunTextCorpusOnce(0x50524F4A46494C45ull,
                                  {R"({"library":"game","build":[["cmake","--build","build"]]})",
                                   R"({"schema_version":1,"source_dir":"code/src"})"},
                                  320u, FuzzProjectFile);
#endif
  return 0;
}
