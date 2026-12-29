#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include <IconsLucide.h>
#include <imgui.h>

#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/zip_pack.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/platform/filesystem.hpp>

#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/theme_service.hpp"
#include "modules/editor_theme/theme_tokens.hpp"
#include "modules/editor_theme/ui_motion.hpp"
#include "rhi_imgui/imgui_renderer.hpp"

using namespace mosaic;
using namespace mosaic::editor;

namespace {

constexpr const char *kThemes[] = {"twilight", "frost",  "obsidian", "aurora",
                                   "ember",    "orchid", "tidal",    "blossom"};

void MountSource(Assets &assets) {
  REQUIRE(assets.MountPack(EDITOR_SOURCE_ASSETS_DIR).has_value());
}

[[nodiscard]] JsonValue ThemeDocument(const Assets &assets, std::string_view id) {
  auto document = assets.ResolvePatchedJson("themes/" + std::string(id) + ".json");
  REQUIRE(document.has_value());
  return std::move(document->value);
}

[[nodiscard]] ThemeTokens LoadTokens(std::string_view id) {
  Assets assets;
  MountSource(assets);
  auto tokens = ParseThemeTokens(ThemeDocument(assets, id).View());
  REQUIRE_MESSAGE(tokens.has_value(), tokens.error().message);
  return *tokens;
}

[[nodiscard]] std::unique_ptr<ThemeService> MakeService(const Assets &assets,
                                                        std::string_view id = "twilight") {
  auto service = ThemeService::Create(assets, id);
  REQUIRE_MESSAGE(service.has_value(), service.error().message);
  return std::move(*service);
}

/// A directory under the build tree, removed with its contents.
class TempDir {
public:
  explicit TempDir(std::string_view name)
      : path_(PathFromUtf8<std::filesystem::path>(EDITOR_TEST_TEMP_DIR) /
              PathFromUtf8<std::filesystem::path>(name)) {
    std::error_code error;
    std::filesystem::remove_all(path_, error);
    std::filesystem::create_directories(path_, error);
    REQUIRE(!error);
  }
  ~TempDir() {
    std::error_code error;
    std::filesystem::remove_all(path_, error);
  }
  TempDir(const TempDir &) = delete;
  TempDir &operator=(const TempDir &) = delete;

  [[nodiscard]] std::string Path(std::string_view relative = {}) const {
    const std::u8string text =
        (path_ / PathFromUtf8<std::filesystem::path>(relative)).generic_u8string();
    return {text.begin(), text.end()};
  }

private:
  std::filesystem::path path_;
};

void Write(const std::string &path, std::string_view text) {
  REQUIRE(platform::fs::WriteTextFile(path, text).has_value());
}

[[nodiscard]] f64 Luminance(const glm::vec4 &color) {
  const auto linear = [](f64 channel) {
    return channel <= 0.04045 ? channel / 12.92 : std::pow((channel + 0.055) / 1.055, 2.4);
  };
  return 0.2126 * linear(color.r) + 0.7152 * linear(color.g) + 0.0722 * linear(color.b);
}

[[nodiscard]] f64 Contrast(const glm::vec4 &a, const glm::vec4 &b) {
  const f64 first = Luminance(a);
  const f64 second = Luminance(b);
  return (std::max(first, second) + 0.05) / (std::min(first, second) + 0.05);
}

[[nodiscard]] bool Near(const glm::vec4 &a, const glm::vec4 &b) {
  const glm::vec4 d = a - b;
  return std::abs(d.r) + std::abs(d.g) + std::abs(d.b) + std::abs(d.a) < 1e-4f;
}

class ImGuiScope {
public:
  ImGuiScope() : context_(ImGui::CreateContext()) {
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    // Fonts are rasterized on demand, which needs a renderer that takes texture updates.
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.DisplaySize = ImVec2(800.0f, 600.0f);
  }
  ~ImGuiScope() { ImGui::DestroyContext(context_); }
  ImGuiScope(const ImGuiScope &) = delete;
  ImGuiScope &operator=(const ImGuiScope &) = delete;

private:
  ImGuiContext *context_;
};

[[nodiscard]] bool Same(const ImVec4 &a, const ImVec4 &b) {
  return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w;
}

[[nodiscard]] bool Same(const ImVec2 &a, const ImVec2 &b) { return a.x == b.x && a.y == b.y; }

struct Sizes {
  ImVec2 window_padding, frame_padding, cell_padding, item_spacing;
  f32 window_rounding, child_rounding, frame_rounding, popup_rounding, grab_rounding, tab_rounding,
      window_border, frame_border, docking_separator;
};

void CheckSizes(const Sizes &expected) {
  const ImGuiStyle &style = ImGui::GetStyle();
  CHECK(Same(style.WindowPadding, expected.window_padding));
  CHECK(Same(style.FramePadding, expected.frame_padding));
  CHECK(Same(style.CellPadding, expected.cell_padding));
  CHECK(Same(style.ItemSpacing, expected.item_spacing));
  CHECK(style.WindowRounding == expected.window_rounding);
  CHECK(style.ChildRounding == expected.child_rounding);
  CHECK(style.FrameRounding == expected.frame_rounding);
  CHECK(style.PopupRounding == expected.popup_rounding);
  CHECK(style.GrabRounding == expected.grab_rounding);
  CHECK(style.TabRounding == expected.tab_rounding);
  CHECK(style.WindowBorderSize == expected.window_border);
  CHECK(style.FrameBorderSize == expected.frame_border);
  CHECK(style.DockingSeparatorSize == expected.docking_separator);
}

void CheckSameStyle(const ImGuiStyle &expected) {
  const ImGuiStyle &style = ImGui::GetStyle();
  CHECK(Same(style.WindowPadding, expected.WindowPadding));
  CHECK(Same(style.ItemSpacing, expected.ItemSpacing));
  CHECK(Same(style.ItemInnerSpacing, expected.ItemInnerSpacing));
  CHECK(style.ScrollbarSize == expected.ScrollbarSize);
  CHECK(style.IndentSpacing == expected.IndentSpacing);
  CHECK(style.GrabMinSize == expected.GrabMinSize);
  CHECK(style.FrameRounding == expected.FrameRounding);
  CHECK(style.FontSizeBase == expected.FontSizeBase);
  CHECK(style.FontScaleMain == expected.FontScaleMain);
  for (int i = 0; i < ImGuiCol_COUNT; ++i)
    CHECK(Same(style.Colors[i], expected.Colors[i]));
}

/// Calls `done` until it returns true, for at most five seconds.
template <typename Fn> [[nodiscard]] bool WaitUntil(Fn done) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline) {
    if (done())
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return false;
}

} // namespace

TEST_CASE("every theme parses, and writing it reads back equal") {
  Assets assets;
  MountSource(assets);
  for (const char *id : kThemes) {
    CAPTURE(id);
    const auto tokens = ParseThemeTokens(ThemeDocument(assets, id).View());
    REQUIRE_MESSAGE(tokens.has_value(), tokens.error().message);
    const std::string text = WriteThemeTokens(*tokens).Dump(2);
    const auto document = JsonValue::Parse(text);
    REQUIRE(document.has_value());
    const auto again = ParseThemeTokens(document->View());
    REQUIRE_MESSAGE(again.has_value(), again.error().message);
    CHECK(*again == *tokens);
  }

  const ThemeTokens twilight = LoadTokens("twilight");
  CHECK(twilight.polarity == ThemePolarity::Dark);
  CHECK(twilight.backdrop.os_effect == OsBackdrop::Acrylic);
  CHECK(twilight.backdrop.gradient.count == 3u);
  CHECK(Near(twilight.colors.accent, {0x7A / 255.0f, 0xA2 / 255.0f, 0xF7 / 255.0f, 1.0f}));
  CHECK(Near(twilight.glass_overlays.surface, {19 / 255.0f, 21 / 255.0f, 31 / 255.0f, 0.84f}));
  CHECK(LoadTokens("frost").polarity == ThemePolarity::Light);
}

TEST_CASE("a bad document fails with the offending key") {
  Assets assets;
  MountSource(assets);
  const JsonValue base = ThemeDocument(assets, "twilight");

  struct Case {
    const char *patch;
    const char *key;
  };
  // Each patch is merged over a valid theme; null removes a key.
  const Case cases[] = {
      {R"({"backdrop": {"tint_opacity": null}})", "backdrop.tint_opacity: missing key"},
      {R"({"colors": {"accnet": "#000000"}})", "colors.accnet: unknown key"},
      {R"({"extra": 1})", "extra: unknown key"},
      {R"({"geometry": {"content_gap_px": "8"}})", "geometry.content_gap_px: expected a number"},
      {R"({"backdrop": {"grey_out_inactive": 1}})", "backdrop.grey_out_inactive: expected"},
      {R"({"name": ""})", "name: expected a non-empty string"},
      {R"({"colors": 3})", "colors: expected an object"},
      {R"({"backdrop": {"tint_opacity": 1.5}})", "backdrop.tint_opacity: expected a number"},
      {R"({"typography": {"base_size_px": 0}})", "typography.base_size_px"},
      {R"({"colors": {"accent": "#GG0000"}})", "colors.accent: expected"},
      {R"({"colors": {"danger": "#12345"}})", "colors.danger: expected"},
      {R"({"glass_overlays": {"surface_rgba": [0, 0, 0, 2]}})", "glass_overlays.surface_rgba"},
      {R"({"glass_overlays": {"border_rgba": [256, 0, 0, 1]}})", "glass_overlays.border_rgba"},
      {R"({"backdrop": {"gradient_stops": ["#000000", "blue"]}})",
       "backdrop.gradient_stops[1]: expected"},
      {R"({"backdrop": {"gradient_stops": ["#000000"]}})", "backdrop.gradient_stops: expected"},
      {R"({"backdrop": {"os_effect": "blur"}})", "backdrop.os_effect: expected one of"},
      {R"({"colors": {"chart": ["#000000"]}})", "colors.chart: expected 8 colors"},
      {R"({"geometry": {"density": 3}})", "geometry.density: expected a number"},
      {R"({"polarity": "dim"})", "polarity: expected one of"},
      {R"({"schema_version": 2, "added_later": 1})", "schema_version: expected 1"},
  };
  for (const Case &bad : cases) {
    CAPTURE(bad.patch);
    const auto patch = JsonValue::Parse(bad.patch);
    REQUIRE(patch.has_value());
    JsonValue document = base;
    document.MergePatch(patch->View());
    const auto tokens = ParseThemeTokens(document.View());
    REQUIRE_FALSE(tokens.has_value());
    CHECK(tokens.error().category == ErrorCategory::ParseFailure);
    CAPTURE(tokens.error().message);
    CHECK(tokens.error().message.find(bad.key) != std::string::npos);
  }

  const auto array = ParseThemeTokens(JsonValue::Array().View());
  REQUIRE_FALSE(array.has_value());
  CHECK(array.error().message.find("expected an object") != std::string::npos);
}

TEST_CASE("blending moves colors and lengths and ends on the target") {
  ThemeTokens from = LoadTokens("twilight");
  ThemeTokens to = LoadTokens("frost");
  from.backdrop.gradient.count = 2u;
  from.backdrop.gradient.stops = {glm::vec4(0.0f, 0.0f, 0.0f, 1.0f),
                                  glm::vec4(1.0f, 0.0f, 0.0f, 1.0f), glm::vec4(0.0f)};
  from.geometry.sidebar_rail_px = 40.0f;
  to.geometry.sidebar_rail_px = 60.0f;
  from.backdrop.gradient_angle_deg = 350.0f;
  to.backdrop.gradient_angle_deg = 10.0f;

  const ThemeTokens start = LerpThemeTokens(from, to, 0.0f);
  CHECK(start.backdrop.gradient.count == 3u);
  CHECK(Near(start.backdrop.gradient.stops[1], {0.5f, 0.0f, 0.0f, 1.0f}));
  CHECK(Near(start.backdrop.gradient.stops[2], {1.0f, 0.0f, 0.0f, 1.0f}));
  CHECK(start.colors.accent == from.colors.accent);
  CHECK(start.polarity == ThemePolarity::Light); // not blended
  CHECK(start.name == "Frost");

  const ThemeTokens half = LerpThemeTokens(from, to, 0.5f);
  CHECK(Near(half.backdrop.gradient.stops[1],
             0.5f * glm::vec4(0.5f, 0.0f, 0.0f, 1.0f) + 0.5f * to.backdrop.gradient.stops[1]));
  CHECK(Near(half.colors.text_primary, 0.5f * (from.colors.text_primary + to.colors.text_primary)));
  CHECK(half.geometry.sidebar_rail_px == doctest::Approx(50.0f));
  CHECK(half.backdrop.gradient_angle_deg == doctest::Approx(360.0f)); // the short way

  CHECK(LerpThemeTokens(from, to, 1.0f) == to);
  // Back to two stops: three on the way, exactly the two-stop target at the end.
  CHECK(LerpThemeTokens(to, from, 0.5f).backdrop.gradient.count == 3u);
  CHECK(LerpThemeTokens(to, from, 1.0f) == from);
}

TEST_CASE("axes, chart colors and density are optional") {
  const ThemeTokens twilight = LoadTokens("twilight"); // its file names none of them
  CHECK(twilight.colors.axis_x == twilight.colors.danger);
  CHECK(twilight.colors.axis_y == twilight.colors.success);
  CHECK(twilight.colors.chart == DefaultChartColors(ThemePolarity::Dark));
  CHECK(LoadTokens("frost").colors.chart == DefaultChartColors(ThemePolarity::Light));
  CHECK(twilight.geometry.density == 1.0f);

  ThemeTokens own = twilight;
  own.colors.axis_z = glm::vec4(1.0f, 0.0f, 1.0f, 1.0f);
  own.colors.chart[7] = glm::vec4(0.0f, 1.0f, 1.0f, 1.0f);
  own.geometry.density = 0.5f;
  const auto read = ParseThemeTokens(WriteThemeTokens(own).View());
  REQUIRE(read.has_value());
  CHECK(read->colors.axis_z == own.colors.axis_z);
  CHECK(read->colors.chart[7] == own.colors.chart[7]);
  CHECK(LerpThemeTokens(twilight, own, 0.5f).geometry.density == doctest::Approx(0.75f));

  const ImGuiScope imgui;
  ApplyEditorStyle(*read, 1.0f);
  CHECK(Same(ImGui::GetStyle().FramePadding, ImVec2(5.0f, 3.0f)));
}

TEST_CASE("the drifting lights are optional and default to the accents") {
  const ThemeTokens twilight = LoadTokens("twilight"); // its file does not name them
  CHECK(twilight.backdrop.lights.count == 2u);
  CHECK(twilight.backdrop.lights.stops[0] == twilight.colors.accent);
  CHECK(twilight.backdrop.light_intensity > 0.0f);

  ThemeTokens aurora = LoadTokens("aurora");
  CHECK(aurora.backdrop.lights.count == 3u);
  aurora.backdrop.light_intensity = 0.0f;
  aurora.backdrop.light_speed = 2.5f;
  const JsonValue written = WriteThemeTokens(aurora);
  const auto read = ParseThemeTokens(written.View());
  REQUIRE(read.has_value());
  CHECK(read->backdrop.lights == aurora.backdrop.lights);
  CHECK(read->backdrop.light_intensity == 0.0f);
  CHECK(read->backdrop.light_speed == 2.5f);
}

TEST_CASE("reduced motion ends every animation at once") {
  ImGui::CreateContext();
  ImGui::GetIO().IniFilename = nullptr;
  ImGui::GetIO().DisplaySize = ImVec2(100.0f, 100.0f);
  ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
  ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  ImGui::NewFrame();
  CHECK_FALSE(ReducedMotion());
  CHECK(AnimFloat(1u, 1.0f, kHoverSpeed, 0.0f) < 0.9f);
  ImGui::EndFrame();
  ImGui::NewFrame();
  SetReducedMotion(true);
  CHECK(AnimFloat(1u, 1.0f, kHoverSpeed, 0.0f) == 1.0f);
  CHECK(AnimFloat(2u, 1.0f, kHoverSpeed, 0.0f) == 1.0f);
  CHECK(Damp(0.0f, 5.0f, kSelectSpeed, MotionDelta()) == 5.0f);
  ImGui::EndFrame();
  ImGui::DestroyContext();
}

TEST_CASE("text stays readable on the glass surface and on every gradient stop") {
  for (const char *id : kThemes) {
    CAPTURE(std::string(id));
    const ThemeTokens tokens = LoadTokens(id);
    const glm::vec4 surface = tokens.glass_overlays.surface;
    std::vector<glm::vec4> backgrounds{surface};
    for (u32 i = 0u; i < tokens.backdrop.gradient.count; ++i) {
      const glm::vec4 stop = tokens.backdrop.gradient.stops[i];
      backgrounds.push_back(stop);
      backgrounds.push_back(stop + (surface - stop) * surface.a); // the card over that stop
      for (u32 light = 0u; light < tokens.backdrop.lights.count; ++light) {
        const f32 strength = kLightStrength * tokens.backdrop.light_intensity;
        const glm::vec4 lit = stop + (tokens.backdrop.lights.stops[light] - stop) * strength;
        backgrounds.push_back(lit);
        backgrounds.push_back(lit + (surface - lit) * surface.a);
      }
    }
    for (const glm::vec4 &background : backgrounds) {
      CHECK(Contrast(tokens.colors.text_primary, background) >= 7.0);
      CHECK(Contrast(tokens.colors.text_muted, background) >= 4.5);
    }
  }
}

TEST_CASE("an interrupted transition continues from the blended value") {
  Assets assets;
  MountSource(assets);
  const auto service = MakeService(assets);
  CHECK_FALSE(service->Update(0.016f));

  const ThemeTokens twilight = service->Current();
  REQUIRE(service->SetTheme("frost").has_value());
  CHECK(service->ActiveId() == "frost");
  CHECK(service->Current() == twilight); // moves in Update
  CHECK(service->Update(0.075f));
  const ThemeTokens middle = service->Current();
  CHECK(Near(middle.colors.accent,
             0.5f * (twilight.colors.accent + service->Target().colors.accent)));

  REQUIRE(service->SetTheme("obsidian").has_value());
  (void)service->Update(0.0f);
  CHECK(service->Current().colors == middle.colors);
  CHECK(service->Current().backdrop.gradient == middle.backdrop.gradient);

  CHECK(service->Update(0.075f));
  CHECK(Near(service->Current().colors.accent,
             0.5f * (middle.colors.accent + service->Target().colors.accent)));
  CHECK(service->Update(0.1f));
  CHECK(service->Current() == service->Target());
  CHECK(service->Target() == LoadTokens("obsidian"));
  CHECK_FALSE(service->Update(0.016f));
}

TEST_CASE("themes are listed by name, and a theme that cannot load changes nothing") {
  Assets assets;
  MountSource(assets);
  const auto service = MakeService(assets);
  const std::vector<ThemeEntry> themes = service->Available();
  REQUIRE(themes.size() == std::size(kThemes));
  CHECK(std::ranges::is_sorted(themes, {}, &ThemeEntry::name));
  CHECK(themes.front().id == "aurora");
  CHECK(themes.back().name == "Twilight");

  CHECK_FALSE(service->SetTheme("missing").has_value());
  CHECK(service->ActiveId() == "twilight");
  CHECK_FALSE(service->Update(0.016f));
  CHECK_FALSE(ThemeService::Create(assets, "missing").has_value());
  CHECK_FALSE(service->WatchDirectory(EDITOR_TEST_TEMP_DIR "/no_such_directory").has_value());
}

TEST_CASE("a gradient override replaces the theme's gradient until it is removed") {
  Assets assets;
  MountSource(assets);
  const auto service = MakeService(assets);
  const ThemeGradient own = service->Target().backdrop.gradient;
  ThemeGradient workspace;
  workspace.count = 2u;
  workspace.stops = {glm::vec4(0.1f, 0.0f, 0.0f, 1.0f), glm::vec4(0.0f, 0.1f, 0.0f, 1.0f),
                     glm::vec4(0.0f)};

  service->SetGradientOverride(workspace);
  CHECK(service->Target().backdrop.gradient == workspace);
  CHECK(service->Current().backdrop.gradient == own);
  (void)service->Update(1.0f);
  CHECK(service->Current().backdrop.gradient == workspace);

  REQUIRE(service->SetTheme("obsidian").has_value());
  CHECK(service->Target().backdrop.gradient == workspace);

  ThemeTokens preview = LoadTokens("frost");
  service->SetPreview(preview);
  CHECK(service->Target().colors == preview.colors);
  service->SetGradientOverride(std::nullopt);
  CHECK(service->Target() == preview);
  REQUIRE(service->Reload().has_value());
  CHECK(service->Target() == LoadTokens("obsidian"));
}

TEST_CASE("a theme file is reloaded when it changes, and a broken one is not taken") {
  Assets source;
  MountSource(source);
  JsonValue document = ThemeDocument(source, "twilight");

  const TempDir directory("reload");
  const std::string file = directory.Path("themes/twilight.json");
  Write(file, document.Dump(2));
  Assets assets;
  REQUIRE(assets.MountDirectory("reload_test", directory.Path()).has_value());
  const auto service = MakeService(assets);
  REQUIRE(service->WatchDirectory(directory.Path("themes")).has_value());

  const auto with_accent = [&document](const char *accent) {
    const auto patch =
        JsonValue::Parse(std::string(R"({"colors": {"accent": ")") + accent + R"("}})");
    REQUIRE(patch.has_value());
    document.MergePatch(patch->View());
    return document.Dump(2);
  };
  const auto accent_is = [&service](f32 red) {
    (void)service->Update(0.02f);
    return std::abs(service->Current().colors.accent.r - red) < 1e-4f;
  };

  Write(file, with_accent("#400000"));
  REQUIRE(WaitUntil([&] { return accent_is(0x40 / 255.0f); }));
  CHECK(service->LastError().empty());

  const std::string whole = with_accent("#800000");
  Write(file, std::string_view(whole).substr(0, whole.size() / 2));
  REQUIRE(WaitUntil([&] {
    (void)service->Update(0.02f);
    return !service->LastError().empty();
  }));
  CHECK(service->LastError().find("twilight.json") != std::string::npos);
  CHECK(accent_is(0x40 / 255.0f));
  CHECK(service->Current() == service->Target());

  Write(file, whole);
  REQUIRE(WaitUntil([&] { return accent_is(0x80 / 255.0f); }));
  CHECK(service->LastError().empty());
}

TEST_CASE("a theme mod in a zip pack patches the base theme") {
  const TempDir directory("mod");
  Write(directory.Path("engine/pack.json"),
        R"({"id": "engine", "version": "1.0.0", "host_api": "^0.2.0", "load_order": 0})");

  const std::string_view manifest =
      R"({"id": "test.theme_mod", "version": "1.0.0", "host_api": "^0.2.0", "load_order": 20,
          "deps": ["mosaic.editor.base"]})";
  const std::string_view patch = R"({
    "colors": {"accent": "#FF8800"},
    "backdrop": {
      "gradient_stops": ["#101010", "#302010"]
    }
  })";
  const auto bytes = [](std::string_view text) {
    return std::vector<u8>(text.begin(), text.end());
  };
  const ZipEntryInput entries[] = {{.path = "pack.json", .data = bytes(manifest)},
                                   {.path = "themes/twilight.json", .data = bytes(patch)}};
  const std::string zip = directory.Path("theme_mod.zip");
  REQUIRE(WriteZipArchive(zip, entries).has_value());

  const std::string engine = directory.Path("engine");
  const std::string_view packs[] = {engine, EDITOR_SOURCE_ASSETS_DIR, zip};
  Assets assets;
  const auto mounted = assets.MountPackSet(packs);
  REQUIRE_MESSAGE(mounted.has_value(), mounted.error().message);

  const ThemeTokens base = LoadTokens("twilight");
  const ThemeTokens modded = MakeService(assets)->Current();
  CHECK(Near(modded.colors.accent, {1.0f, 0x88 / 255.0f, 0.0f, 1.0f}));
  CHECK(modded.backdrop.gradient.count == 2u);
  CHECK(
      Near(modded.backdrop.gradient.stops[1], {0x30 / 255.0f, 0x20 / 255.0f, 0x10 / 255.0f, 1.0f}));
  CHECK(modded.colors.accent_hover == base.colors.accent_hover);
  CHECK(modded.backdrop.gradient_angle_deg == base.backdrop.gradient_angle_deg);
}

TEST_CASE("the style has the listed sizes at any scale and never accumulates") {
  const ImGuiScope imgui;
  const ThemeTokens twilight = LoadTokens("twilight");

  ApplyEditorStyle(twilight, 1.0f);
  CheckSizes({{10, 10}, {10, 6}, {6, 4}, {8, 6}, 10, 8, 6, 10, 6, 6, 1, 1, 8});
  CHECK(ImGui::GetStyle().FontSizeBase == 14.5f);
  CHECK(ImGui::GetStyle().FontScaleMain == 1.0f);
  const ImGuiStyle once = ImGui::GetStyle();
  ApplyEditorStyle(twilight, 1.0f);
  CheckSameStyle(once);

  ApplyEditorStyle(twilight, 1.5f);
  CheckSizes({{15, 15}, {15, 9}, {9, 6}, {12, 9}, 15, 12, 9, 15, 9, 9, 1, 1, 12});
  CHECK(ImGui::GetStyle().FontSizeBase == 14.5f);
  CHECK(ImGui::GetStyle().FontScaleMain == 1.5f);

  ApplyEditorStyle(twilight, 1.0f);
  CheckSameStyle(once);

  ApplyEditorStyle(twilight, 0.75f);
  CHECK(ImGui::GetStyle().WindowBorderSize == 1.0f);

  ThemeTokens square = twilight;
  square.geometry.panel_rounding_px = 0.0f;
  square.geometry.content_gap_px = 4.0f;
  ApplyEditorStyle(square, 1.0f);
  CHECK(ImGui::GetStyle().ChildRounding == 0.0f);
  CHECK(ImGui::GetStyle().DockingSeparatorSize == 4.0f);
}

TEST_CASE("no color of ImGui's own themes is left") {
  const ImGuiScope imgui;
  ImGuiStyle stock_dark;
  ImGui::StyleColorsDark(&stock_dark);
  ImGuiStyle stock_light;
  ImGui::StyleColorsLight(&stock_light);

  for (const char *id : kThemes) {
    CAPTURE(id);
    const ThemeTokens tokens = LoadTokens(id);
    ApplyEditorStyle(tokens, 1.0f);
    const ImVec4 *colors = ImGui::GetStyle().Colors;
    for (int i = 0; i < ImGuiCol_COUNT; ++i) {
      if (colors[i].w == 0.0f)
        continue;
      CAPTURE(ImGui::GetStyleColorName(i));
      CHECK_FALSE(Same(colors[i], stock_dark.Colors[i]));
      CHECK_FALSE(Same(colors[i], stock_light.Colors[i]));
    }
    const f32 veil = tokens.polarity == ThemePolarity::Dark ? 1.0f : 0.0f;
    CHECK(colors[ImGuiCol_WindowBg].w == 0.0f);
    CHECK(Same(colors[ImGuiCol_Header], ImVec4(veil, veil, veil, 0.06f)));
    CHECK(Same(colors[ImGuiCol_HeaderHovered], ImVec4(veil, veil, veil, 0.11f)));
    CHECK(Same(colors[ImGuiCol_Border], ImVec4(veil, veil, veil, 0.12f)));
    ImVec4 active = ToImVec4(tokens.colors.accent);
    active.w = 0.26f;
    CHECK(Same(colors[ImGuiCol_HeaderActive], active));
  }
}

TEST_CASE("every font draws the icons, centered on its capitals") {
  const ImGuiScope imgui;
  Assets assets;
  MountSource(assets);
  ThemeTokens::Typography typography = LoadTokens("twilight").typography;

  typography.mono_font = "fonts/missing.ttf";
  CHECK_FALSE(LoadEditorFonts(assets, typography).has_value());
  CHECK(ImGui::GetIO().Fonts->Fonts.Size == 0);

  typography = LoadTokens("twilight").typography;
  const auto fonts = LoadEditorFonts(assets, typography);
  REQUIRE_MESSAGE(fonts.has_value(), fonts.error().message);
  CHECK(ImGui::GetIO().FontDefault == fonts->ui);

  ImGui::NewFrame();
  for (ImFont *font : {fonts->ui, fonts->ui_bold, fonts->mono}) {
    for (const f32 scale : {1.0f, 1.5f, 2.0f}) {
      CAPTURE(scale);
      ImFontBaked *baked = font->GetFontBaked(typography.base_size_px * scale);
      // U+E167 is ICON_LC_SQUARE; the text fonts have private use glyphs of their own there.
      const ImFontGlyph *icon = baked->FindGlyphNoFallback(0xE167);
      const ImFontGlyph *capital = baked->FindGlyphNoFallback('H');
      REQUIRE(icon != nullptr);
      REQUIRE(capital != nullptr);
      CHECK(icon->SourceIdx == 1);
      const f32 offset = (icon->Y0 + icon->Y1) * 0.5f - (capital->Y0 + capital->Y1) * 0.5f;
      CAPTURE(offset);
      CHECK(std::abs(offset) <= 1.0f);
    }
  }
  ImGui::EndFrame();
}

TEST_CASE("a glass surface draws the blurred content first and covers its whole rectangle") {
  const ImGuiScope imgui;
  const ThemeTokens twilight = LoadTokens("twilight");
  ApplyEditorStyle(twilight, 1.0f);
  Assets assets;
  MountSource(assets);
  REQUIRE(LoadEditorFonts(assets, twilight.typography).has_value());

  ImGui::NewFrame();
  ImGui::SetNextWindowPos(ImVec2(100.0f, 50.0f));
  ImGui::SetNextWindowSize(ImVec2(300.0f, 200.0f));
  ImGui::Begin("card", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoBackground);
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  DrawGlassSurface(draw_list, ImVec2(100.0f, 50.0f), ImVec2(400.0f, 250.0f), 8.0f, twilight);
  ImGui::End();
  ImGui::Render();

  const ImDrawCmd *glass = nullptr;
  const ImDrawCmd *tint = nullptr;
  for (const ImDrawCmd &command : draw_list.CmdBuffer) {
    if (command.ElemCount == 0u)
      continue;
    if (command.TexRef._TexData == nullptr && command.TexRef._TexID == kBackdropTexture)
      glass = &command;
    else if (glass != nullptr && tint == nullptr)
      tint = &command;
  }
  REQUIRE(glass != nullptr);
  REQUIRE(tint != nullptr); // the surface and border lie over the blurred content
  CHECK(glass->ClipRect.x == 100.0f);
  CHECK(glass->ClipRect.z == 400.0f);
}

TEST_CASE("a new interface starts without the motion state of the one before it") {
  // The allocator often places the new context where the old one was.
  for (int i = 0; i < 20; ++i) {
    const ImGuiScope imgui;
    CHECK_FALSE(ReducedMotion());
    SetReducedMotion(true);
  }
}

TEST_CASE("what comes and goes fades both ways and starts over when it returns") {
  const ImGuiScope imgui;
  const ThemeTokens twilight = LoadTokens("twilight");
  ApplyEditorStyle(twilight, 1.0f);
  Assets assets;
  MountSource(assets);
  REQUIRE(LoadEditorFonts(assets, twilight.typography).has_value());
  const auto frame = [](bool drawn, bool shown) {
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    const f32 t = drawn ? Presence(77u, shown) : -1.0f;
    ImGui::EndFrame();
    return t;
  };
  const f32 first = frame(true, true);
  CHECK(first > 0.0f);
  CHECK(first < 1.0f);
  f32 t = first;
  for (int i = 0; i < 120; ++i)
    t = frame(true, true);
  CHECK(t == doctest::Approx(1.0f));

  CHECK(frame(true, false) < 1.0f);
  int left = 1;
  while (frame(true, false) > 0.0f && left < 120)
    ++left;
  CHECK(left > 3);
  CHECK(left < 30);

  // Away without having left: it enters again from the start.
  for (int i = 0; i < 120; ++i)
    (void)frame(true, true);
  (void)frame(false, true);
  (void)frame(false, true);
  CHECK(frame(true, true) == doctest::Approx(first));

  SetReducedMotion(true);
  CHECK(frame(true, false) == 0.0f);
  CHECK(frame(true, true) == 1.0f);
  SetReducedMotion(false);
}
