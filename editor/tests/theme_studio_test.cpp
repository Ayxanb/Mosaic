// Editing, saving, exporting and adding themes, without a window.
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <doctest/doctest.h>
#include <glm/common.hpp>

#include <mosaic/app/app.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/base/path_arg.hpp>

#include "host/editor_content.hpp"
#include "modules/editor_core/notifications.hpp"
#include "modules/editor_core/unsaved_changes.hpp"
#include "modules/editor_theme/theme_choice.hpp"
#include "modules/editor_theme/theme_service.hpp"
#include "modules/editor_theme_studio/theme_colors.hpp"
#include "modules/editor_theme_studio/theme_library.hpp"
#include "modules/editor_theme_studio/theme_studio.hpp"

namespace {

namespace fs = std::filesystem;
using namespace mosaic;
using namespace mosaic::editor;

template <typename T> T Require(Result<T> result) {
  if (!result) {
    FAIL(result.error().message);
  }
  return std::move(*result);
}
void Require(const VoidResult &result) {
  if (!result) {
    FAIL(result.error().message);
  }
}

[[nodiscard]] fs::path EmptyDir(const char *name) {
  const fs::path dir = PathFromUtf8<fs::path>(EDITOR_TEST_TMP) / name;
  std::error_code ec;
  fs::remove_all(dir, ec);
  fs::create_directories(dir);
  return dir;
}
[[nodiscard]] std::string Utf8(const fs::path &path) { return std::string(PathArg(path).Utf8()); }

[[nodiscard]] std::string ReadAll(const fs::path &file) {
  std::ifstream in(file, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}

/// The editor's content as the program mounts it at a start, with the mods of `user`.
struct Content {
  Assets assets{};
  std::vector<std::string> skipped{};
  explicit Content(const fs::path &user) {
    skipped = Require(MountEditorContent(assets, Utf8(user / "theme_mods")));
  }
};

[[nodiscard]] bool Near(const glm::vec4 &a, const glm::vec4 &b, f32 off = 0.003f) {
  const glm::vec4 apart = glm::abs(a - b);
  return std::max({apart.r, apart.g, apart.b, apart.a}) <= off;
}

TEST_CASE("every color has a place on the field and comes back from it") {
  for (u32 r = 0u; r <= 255u; r += 15u) {
    for (u32 g = 0u; g <= 255u; g += 15u) {
      for (u32 b = 0u; b <= 255u; b += 15u) {
        const glm::vec4 color(static_cast<f32>(r) / 255.0f, static_cast<f32>(g) / 255.0f,
                              static_cast<f32>(b) / 255.0f, 1.0f);
        const FieldColor field = ToField(color);
        REQUIRE(field.position.x >= 0.0f);
        REQUIRE(field.position.x <= 1.0f);
        REQUIRE(field.position.y >= 0.0f);
        REQUIRE(field.position.y <= 1.0f);
        REQUIRE(Near(FromField(field), color, 0.0001f));
      }
    }
  }
  CHECK(ToField({0.2f, 0.2f, 0.2f, 1.0f}).position == glm::vec2(0.0f, 1.0f));
  CHECK(Near(FromField({.position = {1.0f, 0.0f}, .brightness = 1.0f}), {1, 0, 0, 1}));
  CHECK(Near(FromField({.position = {-3.0f, 9.0f}, .brightness = 2.0f}), {1, 1, 1, 1}));
}

TEST_CASE("stops are added between and removed anywhere") {
  ThemeGradient gradient{.stops = {{{0, 0, 0, 1}, {1, 1, 1, 1}}}, .count = 2u};
  const ThemeGradient before = gradient;
  RemoveStop(gradient, 0u);
  CHECK(gradient == before);
  AddStop(gradient);
  CHECK(gradient.count == 3u);
  CHECK(Near(gradient.stops[1], {0.5f, 0.5f, 0.5f, 1.0f}));
  const ThemeGradient three = gradient;
  AddStop(gradient);
  CHECK(gradient == three);
  RemoveStop(gradient, 1u);
  CHECK(gradient == before);
  AddStop(gradient);
  RemoveStop(gradient, 0u);
  CHECK(Near(gradient.stops[0], {0.5f, 0.5f, 0.5f, 1.0f}));
}

TEST_CASE("contrast") {
  CHECK(Contrast({1, 1, 1, 1}, {0, 0, 0, 1}) == doctest::Approx(21.0f));
  CHECK(Contrast({0.3f, 0.3f, 0.3f, 1}, {0.3f, 0.3f, 0.3f, 1}) == doctest::Approx(1.0f));
  const Content content(EmptyDir("contrast"));
  const auto theme = Require(ThemeService::Create(content.assets, "twilight"));
  ThemeTokens tokens = theme->Loaded();
  CHECK(WorstTextContrast(tokens) >= kReadableContrast);
  tokens.colors.text_muted = tokens.glass_overlays.surface;
  CHECK(WorstTextContrast(tokens) < 2.0f);
}

TEST_CASE("names give ids that are safe in paths") {
  CHECK(ThemeIdOf("My Twilight") == "my-twilight");
  CHECK(ThemeIdOf("  ../../Evil\\name  ") == "evil-name");
  CHECK(ThemeIdOf("Gec\xC9\x99 2") == "gec-2");
  CHECK(ThemeIdOf("\xC9\x99") == "theme");
  CHECK(ThemeIdOf("") == "theme");
}

TEST_CASE("the gradients of workspaces can be switched off, and old files still load") {
  const Content content(EmptyDir("optional"));
  const auto theme = Require(ThemeService::Create(content.assets, "twilight"));
  ThemeTokens tokens = theme->Loaded();
  CHECK(tokens.backdrop.workspace_gradients); // the file does not say
  tokens.backdrop.workspace_gradients = false;
  const JsonValue written = WriteThemeTokens(tokens);
  CHECK_FALSE(Require(ParseThemeTokens(written.View())).backdrop.workspace_gradients);
}

TEST_CASE("an own theme is saved, saved again, and there at the next start") {
  const fs::path user = EmptyDir("save");
  std::string id;
  ThemeTokens tokens;
  {
    Content content(user);
    ThemeLibrary library(content.assets, Utf8(user / "theme_mods"));
    tokens = Require(ThemeService::Create(content.assets, "twilight"))->Loaded();
    tokens.name = "Harbor Night";
    tokens.geometry.content_gap_px = 13.0f;
    id = Require(library.Save(tokens));
    CHECK(id == "harbor-night");
    CHECK(library.IsOwn(id));
    CHECK_FALSE(library.IsOwn("twilight"));
    CHECK_FALSE(library.IsOwn(""));
    CHECK_FALSE(library.Save(tokens, "twilight")); // not one of the user's

    auto theme = Require(ThemeService::Create(content.assets, id));
    CHECK(theme->Loaded() == tokens);
    tokens.geometry.content_gap_px = 4.0f;
    CHECK(Require(library.Save(tokens, id)) == id);
    Require(theme->Reload());
    CHECK(theme->Loaded().geometry.content_gap_px == 4.0f);

    // The same name again is another theme.
    CHECK(Require(library.Save(tokens)) == "harbor-night-2");
    // A theme that would not load is not written.
    ThemeTokens broken = tokens;
    broken.name.clear();
    CHECK_FALSE(library.Save(broken, id));
    broken = tokens;
    broken.geometry.content_gap_px = 1000.0f;
    CHECK_FALSE(library.Save(broken));
  }
  const Content fresh(user);
  CHECK(fresh.skipped.empty());
  const auto theme = Require(ThemeService::Create(fresh.assets, id));
  CHECK(theme->Loaded() == tokens);
  const std::vector<ThemeEntry> entries = theme->Available();
  CHECK(std::ranges::count_if(entries, [](const ThemeEntry &entry) {
          return entry.id.starts_with("harbor-night");
        }) == 2);
}

TEST_CASE("an exported theme loads at a fresh start of another editor") {
  const fs::path files = EmptyDir("export");
  const fs::path zip = files / "Harbor.zip";
  const Content maker(files / "maker");
  ThemeTokens tokens = Require(ThemeService::Create(maker.assets, "obsidian"))->Loaded();
  tokens.name = "Harbor";
  tokens.colors.accent = {1.0f, 0.0f, 0.0f, 1.0f};
  tokens.backdrop.workspace_gradients = false;
  Require(ThemeLibrary::Export(tokens, Utf8(zip)));
  CHECK_FALSE(fs::exists(files / "Harbor.zip.tmp"));

  SUBCASE("put into the directory of mods by hand") {
    fs::create_directories(files / "other/theme_mods");
    fs::copy_file(zip, files / "other/theme_mods/Harbor.zip");
  }
  SUBCASE("added while the editor runs") {
    Content content(files / "other");
    ThemeLibrary library(content.assets, Utf8(files / "other/theme_mods"));
    CHECK(Require(library.Add(Utf8(zip))) == "harbor");
    CHECK(Require(ThemeService::Create(content.assets, "harbor"))->Loaded() == tokens);
    CHECK_FALSE(library.IsOwn("harbor")); // a mounted .zip cannot be written
    CHECK_FALSE(library.Add(Utf8(zip)));  // it is already there
    // Under another name it is the same pack, and the copy does not stay.
    fs::copy_file(zip, files / "Again.zip");
    CHECK_FALSE(library.Add(Utf8(files / "Again.zip")));
    CHECK_FALSE(fs::exists(files / "other/theme_mods/Again.zip"));
    CHECK(fs::exists(files / "other/theme_mods/Harbor.zip"));
  }
  const Content fresh(files / "other");
  CHECK(fresh.skipped.empty());
  CHECK(Require(ThemeService::Create(fresh.assets, "harbor"))->Loaded() == tokens);
}

TEST_CASE("files that are no themes are refused") {
  const fs::path files = EmptyDir("refuse");
  Content content(files);
  ThemeLibrary library(content.assets, Utf8(files / "theme_mods"));
  std::ofstream(files / "text.zip") << "not a zip";
  CHECK_FALSE(library.Add(Utf8(files / "text.zip")));
  const std::string manifest = R"({"id": "x.y", "version": "1.0.0", "host_api": "^0.3.0"})";
  const ZipEntryInput entries[] = {
      {.path = "pack.json", .data = std::vector<u8>(manifest.begin(), manifest.end())}};
  Require(WriteZipArchive(Utf8(files / "empty.zip"), entries));
  CHECK_FALSE(library.Add(Utf8(files / "empty.zip")));
  CHECK_FALSE(library.Add(Utf8(files / "missing.zip")));
  CHECK_FALSE(fs::exists(files / "theme_mods/empty.zip"));
}

TEST_CASE("the chosen theme is remembered") {
  const fs::path state = EmptyDir("choice") / "new";
  CHECK(LoadThemeChoice(Utf8(state)) == kDefaultTheme);
  Require(SaveThemeChoice(Utf8(state), "frost"));
  CHECK(LoadThemeChoice(Utf8(state)) == "frost");
  std::ofstream(state / "theme.json") << "{broken";
  CHECK(LoadThemeChoice(Utf8(state)) == kDefaultTheme);
  std::ofstream(state / "theme.json") << R"({"theme": 3})";
  CHECK(LoadThemeChoice(Utf8(state)) == kDefaultTheme);
  Require(SaveThemeChoice({}, "frost"));
  CHECK(LoadThemeChoice({}) == kDefaultTheme);
}

TEST_CASE("the studio: drafts, saving, reverting and choosing") {
  const fs::path user = EmptyDir("studio");
  App app = Require(App::Create({.worker_threads = 1u}));
  Content content(user);
  const auto theme = Require(ThemeService::Create(content.assets, "twilight"));
  UnsavedChanges unsaved;
  ThemeStudio studio({.app = app, .theme = *theme, .unsaved = unsaved},
                     ThemeLibrary(content.assets, Utf8(user / "theme_mods")), Utf8(user));
  Require(unsaved.Add({.id = ThemeStudio::kDocument,
                       .title = [&] { return studio.Tokens().name; },
                       .is_dirty = [&] { return studio.IsDirty(); },
                       .save = [&]() -> Result<bool> {
                         MOSAIC_TRY(studio.Save());
                         return true;
                       }}));
  CHECK_FALSE(studio.IsDirty());

  ThemeTokens tokens = studio.Tokens();
  tokens.geometry.panel_rounding_px = 20.0f;
  studio.Edit(tokens);
  CHECK(studio.IsDirty());
  CHECK(studio.Tokens().name == "My Twilight");
  CHECK(theme->Target().geometry.panel_rounding_px == 20.0f);

  // Reading the file again does not take the draft away.
  Require(theme->Reload());
  CHECK(theme->Target().geometry.panel_rounding_px != 20.0f);
  studio.Draw(); // closed, so it needs no UI
  CHECK(theme->Target().geometry.panel_rounding_px == 20.0f);

  studio.Revert();
  CHECK_FALSE(studio.IsDirty());
  CHECK(studio.Tokens().name == "Twilight");
  CHECK(theme->Target().geometry.panel_rounding_px != 20.0f);

  studio.Edit(tokens);
  Require(studio.Save());
  CHECK_FALSE(studio.IsDirty());
  CHECK(theme->ActiveId() == "my-twilight");
  CHECK(LoadThemeChoice(Utf8(user)) == "my-twilight");

  // From now on it is written over, whatever it is called.
  tokens = studio.Tokens();
  tokens.name = "Dusk";
  studio.Edit(tokens);
  CHECK(studio.Tokens().name == "Dusk");
  Require(studio.Save());
  CHECK(theme->ActiveId() == "my-twilight");
  CHECK(ReadAll(user / "theme_mods/my-twilight/themes/my-twilight.json").find("Dusk") !=
        std::string::npos);

  // Another theme waits for the answer about the draft.
  tokens.name = "Dawn";
  studio.Edit(tokens);
  studio.Choose("frost");
  CHECK(unsaved.IsAsking());
  CHECK(theme->ActiveId() == "my-twilight");
  Require(unsaved.Answer(UnsavedAnswer::Discard));
  CHECK(theme->ActiveId() == "frost");
  CHECK_FALSE(studio.IsDirty());
  CHECK(LoadThemeChoice(Utf8(user)) == "frost");
}

} // namespace
