#include "modules/editor_theme/theme_tokens.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <initializer_list>
#include <optional>
#include <span>
#include <utility>

#include <glm/common.hpp>

namespace mosaic::editor {

namespace {

constexpr std::initializer_list<std::string_view> kPolarities = {"dark", "light"};
constexpr std::initializer_list<std::string_view> kOsBackdrops = {"none", "acrylic", "mica"};

/// One object of the document. The first problem found anywhere is kept in `error`; reads that
/// fail return a default, so that a whole document can be read before looking at it.
struct Section {
  JsonView object;
  std::string_view name; // empty for the root
  std::optional<Error> &error;

  [[nodiscard]] std::string Path(std::string_view key) const {
    return name.empty() ? std::string(key) : std::format("{}.{}", name, key);
  }

  void Fail(std::string_view path, std::string_view problem) const {
    if (!error)
      error.emplace(ErrorCategory::ParseFailure, std::format("{}: {}", path, problem));
  }

  /// The object must hold exactly these keys, and may hold the optional ones.
  void Keys(std::initializer_list<std::string_view> expected,
            std::initializer_list<std::string_view> optional = {}) const {
    if (!object.IsObject()) {
      Fail(name.empty() ? "theme" : name, "expected an object");
      return;
    }
    object.ForEachMember([&](std::string_view key, JsonView) {
      if (std::ranges::find(expected, key) == expected.end() &&
          std::ranges::find(optional, key) == optional.end())
        Fail(Path(key), "unknown key");
    });
    for (const std::string_view key : expected) {
      if (!object.Contains(key))
        Fail(Path(key), "missing key");
    }
  }

  [[nodiscard]] JsonView Get(std::string_view key) const {
    return object.Find(key).value_or(JsonView{});
  }

  [[nodiscard]] Section Child(std::string_view key) const { return {Get(key), key, error}; }

  [[nodiscard]] f32 Number(std::string_view key, f64 low, f64 high) const {
    const auto value = Get(key).AsF64();
    if (!value) {
      Fail(Path(key), "expected a number");
      return 0.0f;
    }
    if (!(*value >= low && *value <= high)) {
      Fail(Path(key), std::format("expected a number from {} to {}", low, high));
      return 0.0f;
    }
    return static_cast<f32>(*value);
  }

  [[nodiscard]] bool Bool(std::string_view key) const {
    const auto value = Get(key).AsBool();
    if (!value)
      Fail(Path(key), "expected true or false");
    return value.value_or(false);
  }

  [[nodiscard]] std::string Text(std::string_view key) const {
    const auto value = Get(key).AsString();
    if (!value || value->empty()) {
      Fail(Path(key), "expected a non-empty string");
      return {};
    }
    return std::string(*value);
  }

  template <typename Enum>
  [[nodiscard]] Enum Choice(std::string_view key,
                            std::initializer_list<std::string_view> names) const {
    const std::string text = Text(key);
    const auto found = std::ranges::find(names, text);
    if (found == names.end()) {
      std::string allowed;
      for (const std::string_view value : names)
        allowed += std::format("{}\"{}\"", allowed.empty() ? "" : ", ", value);
      Fail(Path(key), std::format("expected one of {}", allowed));
      return Enum{};
    }
    return static_cast<Enum>(found - names.begin());
  }

  [[nodiscard]] glm::vec4 Color(std::string_view key) const { return ColorAt(Get(key), Path(key)); }

  [[nodiscard]] ThemeGradient Gradient(std::string_view key) const {
    const JsonView colors = Get(key);
    ThemeGradient gradient;
    if (!colors.IsArray() || colors.Size() < 2u || colors.Size() > 3u) {
      Fail(Path(key), "expected two or three colors");
      return gradient;
    }
    gradient.count = static_cast<u32>(colors.Size());
    for (u32 i = 0u; i < gradient.count; ++i)
      gradient.stops[i] = ColorAt(colors.At(i), Path(std::format("{}[{}]", key, i)));
    return gradient;
  }

  [[nodiscard]] ChartColors Chart() const {
    constexpr std::string_view key = "chart";
    const JsonView colors = Get(key);
    ChartColors chart{};
    if (!colors.IsArray() || colors.Size() != chart.size()) {
      Fail(Path(key), std::format("expected {} colors", chart.size()));
      return chart;
    }
    for (u32 i = 0u; i < chart.size(); ++i)
      chart[i] = ColorAt(colors.At(i), Path(std::format("{}[{}]", key, i)));
    return chart;
  }

  [[nodiscard]] glm::vec4 ColorAt(JsonView value, const std::string &path) const {
    glm::vec4 color{0.0f, 0.0f, 0.0f, 1.0f};
    if (const auto text = value.AsString()) {
      if ((text->size() == 7u || text->size() == 9u) && text->front() == '#') {
        bool valid = true;
        for (std::size_t i = 0; 1u + 2u * i < text->size(); ++i) {
          const char *first = text->data() + 1u + 2u * i;
          u32 channel = 0u;
          const auto [end, code] = std::from_chars(first, first + 2, channel, 16);
          valid = valid && code == std::errc{} && end == first + 2;
          color[static_cast<int>(i)] = static_cast<f32>(channel) / 255.0f;
        }
        if (valid)
          return color;
      }
    } else if (value.IsArray() && value.Size() == 4u) {
      bool valid = true;
      for (u32 i = 0u; i < 4u; ++i) {
        const auto channel = value.At(i).AsF64();
        const f64 limit = i < 3u ? 255.0 : 1.0;
        valid = valid && channel && *channel >= 0.0 && *channel <= limit;
        if (valid)
          color[static_cast<int>(i)] = static_cast<f32>(*channel / limit);
      }
      if (valid)
        return color;
    }
    Fail(path, "expected \"#RRGGBB\", \"#RRGGBBAA\" or [r, g, b, a] with color from 0 to 255 and "
               "alpha from 0 to 1");
    return color;
  }
};

using Member = std::pair<std::string_view, JsonValue>;

[[nodiscard]] JsonValue Object(std::initializer_list<Member> members) {
  JsonValue object = JsonValue::Object();
  for (const auto &[key, value] : members)
    (void)object.Set(key, value); // cannot fail on an object
  return object;
}

[[nodiscard]] u32 Byte(f32 channel) {
  return static_cast<u32>(std::lround(std::clamp(channel, 0.0f, 1.0f) * 255.0f));
}

[[nodiscard]] JsonValue Hex(const glm::vec4 &color) {
  std::string text =
      std::format("#{:02X}{:02X}{:02X}", Byte(color.r), Byte(color.g), Byte(color.b));
  if (Byte(color.a) != 255u)
    text += std::format("{:02X}", Byte(color.a));
  return JsonValue(std::string_view(text));
}

[[nodiscard]] JsonValue Colors(std::span<const glm::vec4> colors) {
  JsonValue array = JsonValue::Array();
  for (const glm::vec4 &color : colors)
    (void)array.Push(Hex(color));
  return array;
}

[[nodiscard]] JsonValue Colors(const ThemeGradient &gradient) {
  return Colors(std::span(gradient.stops).first(gradient.count));
}

[[nodiscard]] JsonValue Rgba(const glm::vec4 &color) {
  JsonValue array = JsonValue::Array();
  for (const f32 channel : {color.r, color.g, color.b})
    (void)array.Push(JsonValue(Byte(channel)));
  (void)array.Push(JsonValue(color.a));
  return array;
}

[[nodiscard]] JsonValue Name(std::initializer_list<std::string_view> names, u8 index) {
  return JsonValue(names.begin()[index]);
}

} // namespace

ChartColors DefaultChartColors(ThemePolarity polarity) {
  constexpr std::array<u32, 8> kDark = {0x338CEDu, 0xE76624u, 0x00A888u, 0xD28E05u,
                                        0xE24D8Bu, 0x0AAC23u, 0x9887EFu, 0xEB6263u};
  constexpr std::array<u32, 8> kLight = {0x257DE0u, 0xF47230u, 0x00B894u, 0xF2A600u,
                                         0xEE7FACu, 0x008A17u, 0x6A4CE2u, 0xEC4647u};
  const std::array<u32, 8> &hex = polarity == ThemePolarity::Dark ? kDark : kLight;
  ChartColors colors{};
  for (size_t i = 0u; i < colors.size(); ++i)
    colors[i] = glm::vec4(static_cast<f32>(hex[i] >> 16u), static_cast<f32>((hex[i] >> 8u) & 0xFFu),
                          static_cast<f32>(hex[i] & 0xFFu), 255.0f) /
                255.0f;
  return colors;
}

Result<ThemeTokens> ParseThemeTokens(JsonView document) {
  std::optional<Error> error;
  const Section root{document, {}, error};

  // Checked first, so that a file of a later schema is not reported as having unknown keys.
  if (document.IsObject() && root.Get("schema_version").AsI64().value_or(0) != 1)
    root.Fail("schema_version", "expected 1");
  root.Keys({"schema_version", "name", "polarity", "backdrop", "glass_overlays", "geometry",
             "colors", "typography"});

  ThemeTokens tokens;
  tokens.name = root.Text("name");
  tokens.polarity = root.Choice<ThemePolarity>("polarity", kPolarities);

  const Section backdrop = root.Child("backdrop");
  backdrop.Keys({"os_effect", "tint_opacity", "gradient_angle_deg", "gradient_stops", "noise_grain",
                 "grey_out_inactive"},
                {"workspace_gradients", "lights", "light_intensity", "light_speed"});
  if (backdrop.object.Contains("workspace_gradients"))
    tokens.backdrop.workspace_gradients = backdrop.Bool("workspace_gradients");
  tokens.backdrop.os_effect = backdrop.Choice<OsBackdrop>("os_effect", kOsBackdrops);
  tokens.backdrop.tint_opacity = backdrop.Number("tint_opacity", 0.0, 1.0);
  tokens.backdrop.gradient_angle_deg = backdrop.Number("gradient_angle_deg", -360.0, 360.0);
  tokens.backdrop.noise_grain = backdrop.Number("noise_grain", 0.0, 0.1);
  tokens.backdrop.grey_out_inactive = backdrop.Bool("grey_out_inactive");
  tokens.backdrop.gradient = backdrop.Gradient("gradient_stops");
  if (backdrop.object.Contains("light_intensity"))
    tokens.backdrop.light_intensity = backdrop.Number("light_intensity", 0.0, 1.0);
  if (backdrop.object.Contains("light_speed"))
    tokens.backdrop.light_speed = backdrop.Number("light_speed", 0.0, 4.0);

  const Section glass = root.Child("glass_overlays");
  glass.Keys({"blur_radius_px", "surface_rgba", "border_rgba"});
  tokens.glass_overlays.blur_radius_px = glass.Number("blur_radius_px", 0.0, 64.0);
  tokens.glass_overlays.surface = glass.Color("surface_rgba");
  tokens.glass_overlays.border = glass.Color("border_rgba");

  const Section geometry = root.Child("geometry");
  geometry.Keys({"content_gap_px", "viewport_rounding_px", "panel_rounding_px",
                 "control_rounding_px", "sidebar_expanded_px", "sidebar_rail_px",
                 "compact_hover_delay_ms"},
                {"density"});
  tokens.geometry.content_gap_px = geometry.Number("content_gap_px", 0.0, 64.0);
  tokens.geometry.viewport_rounding_px = geometry.Number("viewport_rounding_px", 0.0, 32.0);
  tokens.geometry.panel_rounding_px = geometry.Number("panel_rounding_px", 0.0, 32.0);
  tokens.geometry.control_rounding_px = geometry.Number("control_rounding_px", 0.0, 32.0);
  tokens.geometry.sidebar_expanded_px = geometry.Number("sidebar_expanded_px", 1.0, 1024.0);
  tokens.geometry.sidebar_rail_px = geometry.Number("sidebar_rail_px", 1.0, 1024.0);
  tokens.geometry.compact_hover_delay_ms = geometry.Number("compact_hover_delay_ms", 0.0, 10000.0);
  if (geometry.object.Contains("density"))
    tokens.geometry.density = geometry.Number("density", 0.5, 2.0);

  const Section colors = root.Child("colors");
  colors.Keys(
      {"accent", "accent_hover", "text_primary", "text_muted", "success", "warning", "danger"},
      {"axis_x", "axis_y", "axis_z", "chart"});
  tokens.colors.accent = colors.Color("accent");
  tokens.colors.accent_hover = colors.Color("accent_hover");
  tokens.colors.text_primary = colors.Color("text_primary");
  tokens.colors.text_muted = colors.Color("text_muted");
  tokens.colors.success = colors.Color("success");
  tokens.colors.warning = colors.Color("warning");
  tokens.colors.danger = colors.Color("danger");
  const auto optional = [&colors](const char *key, const glm::vec4 &usual) {
    return colors.object.Contains(key) ? colors.Color(key) : usual;
  };
  tokens.colors.axis_x = optional("axis_x", tokens.colors.danger);
  tokens.colors.axis_y = optional("axis_y", tokens.colors.success);
  tokens.colors.axis_z = optional("axis_z", tokens.colors.axis_z);
  tokens.colors.chart =
      colors.object.Contains("chart") ? colors.Chart() : DefaultChartColors(tokens.polarity);
  tokens.backdrop.lights =
      backdrop.object.Contains("lights")
          ? backdrop.Gradient("lights")
          : ThemeGradient{.stops = {tokens.colors.accent, tokens.colors.accent_hover}, .count = 2u};

  const Section typography = root.Child("typography");
  typography.Keys({"ui_font", "ui_font_bold", "mono_font", "icon_font", "base_size_px"});
  tokens.typography.ui_font = typography.Text("ui_font");
  tokens.typography.ui_font_bold = typography.Text("ui_font_bold");
  tokens.typography.mono_font = typography.Text("mono_font");
  tokens.typography.icon_font = typography.Text("icon_font");
  tokens.typography.base_size_px = typography.Number("base_size_px", 8.0, 48.0);

  if (error)
    return std::unexpected(*std::move(error));
  return tokens;
}

JsonValue WriteThemeTokens(const ThemeTokens &tokens) {
  const ThemeTokens::Backdrop &backdrop = tokens.backdrop;
  const ThemeTokens::GlassOverlays &glass = tokens.glass_overlays;
  const ThemeTokens::Geometry &geometry = tokens.geometry;
  const ThemeTokens::Colors &colors = tokens.colors;
  const ThemeTokens::Typography &typography = tokens.typography;

  return Object({
      {"schema_version", JsonValue(1)},
      {"name", JsonValue(std::string_view(tokens.name))},
      {"polarity", Name(kPolarities, static_cast<u8>(tokens.polarity))},
      {"backdrop", Object({
                       {"os_effect", Name(kOsBackdrops, static_cast<u8>(backdrop.os_effect))},
                       {"tint_opacity", JsonValue(backdrop.tint_opacity)},
                       {"gradient_angle_deg", JsonValue(backdrop.gradient_angle_deg)},
                       {"gradient_stops", Colors(backdrop.gradient)},
                       {"noise_grain", JsonValue(backdrop.noise_grain)},
                       {"grey_out_inactive", JsonValue(backdrop.grey_out_inactive)},
                       {"workspace_gradients", JsonValue(backdrop.workspace_gradients)},
                       {"lights", Colors(backdrop.lights)},
                       {"light_intensity", JsonValue(backdrop.light_intensity)},
                       {"light_speed", JsonValue(backdrop.light_speed)},
                   })},
      {"glass_overlays", Object({
                             {"blur_radius_px", JsonValue(glass.blur_radius_px)},
                             {"surface_rgba", Rgba(glass.surface)},
                             {"border_rgba", Rgba(glass.border)},
                         })},
      {"geometry", Object({
                       {"content_gap_px", JsonValue(geometry.content_gap_px)},
                       {"viewport_rounding_px", JsonValue(geometry.viewport_rounding_px)},
                       {"panel_rounding_px", JsonValue(geometry.panel_rounding_px)},
                       {"control_rounding_px", JsonValue(geometry.control_rounding_px)},
                       {"sidebar_expanded_px", JsonValue(geometry.sidebar_expanded_px)},
                       {"sidebar_rail_px", JsonValue(geometry.sidebar_rail_px)},
                       {"compact_hover_delay_ms", JsonValue(geometry.compact_hover_delay_ms)},
                       {"density", JsonValue(geometry.density)},
                   })},
      {"colors", Object({
                     {"accent", Hex(colors.accent)},
                     {"accent_hover", Hex(colors.accent_hover)},
                     {"text_primary", Hex(colors.text_primary)},
                     {"text_muted", Hex(colors.text_muted)},
                     {"success", Hex(colors.success)},
                     {"warning", Hex(colors.warning)},
                     {"danger", Hex(colors.danger)},
                     {"axis_x", Hex(colors.axis_x)},
                     {"axis_y", Hex(colors.axis_y)},
                     {"axis_z", Hex(colors.axis_z)},
                     {"chart", Colors(colors.chart)},
                 })},
      {"typography", Object({
                         {"ui_font", JsonValue(std::string_view(typography.ui_font))},
                         {"ui_font_bold", JsonValue(std::string_view(typography.ui_font_bold))},
                         {"mono_font", JsonValue(std::string_view(typography.mono_font))},
                         {"icon_font", JsonValue(std::string_view(typography.icon_font))},
                         {"base_size_px", JsonValue(typography.base_size_px)},
                     })},
  });
}

ThemeTokens LerpThemeTokens(const ThemeTokens &from, const ThemeTokens &to, f32 t) {
  if (t >= 1.0f)
    return to;
  t = std::max(t, 0.0f);

  ThemeTokens out = to;
  const auto length = [t](f32 &value, f32 start) { value = std::lerp(start, value, t); };
  const auto color = [t](glm::vec4 &value, const glm::vec4 &start) {
    value = glm::mix(start, value, t);
  };

  length(out.backdrop.tint_opacity, from.backdrop.tint_opacity);
  // The short way around the circle.
  out.backdrop.gradient_angle_deg =
      from.backdrop.gradient_angle_deg +
      t * std::remainder(to.backdrop.gradient_angle_deg - from.backdrop.gradient_angle_deg, 360.0f);
  length(out.backdrop.noise_grain, from.backdrop.noise_grain);

  const auto stops = [&color](ThemeGradient &gradient, ThemeGradient start) {
    if (start.count != gradient.count) {
      // The middle of two stops is their average, so the added stop does not change the picture.
      for (ThemeGradient *two : {&start, &gradient}) {
        if (two->count == 2u) {
          two->stops[2] = two->stops[1];
          two->stops[1] = glm::mix(two->stops[0], two->stops[2], 0.5f);
          two->count = 3u;
        }
      }
    }
    for (u32 i = 0u; i < gradient.count; ++i)
      color(gradient.stops[i], start.stops[i]);
  };
  stops(out.backdrop.gradient, from.backdrop.gradient);
  stops(out.backdrop.lights, from.backdrop.lights);
  length(out.backdrop.light_intensity, from.backdrop.light_intensity);
  length(out.backdrop.light_speed, from.backdrop.light_speed);

  length(out.glass_overlays.blur_radius_px, from.glass_overlays.blur_radius_px);
  color(out.glass_overlays.surface, from.glass_overlays.surface);
  color(out.glass_overlays.border, from.glass_overlays.border);

  length(out.geometry.content_gap_px, from.geometry.content_gap_px);
  length(out.geometry.viewport_rounding_px, from.geometry.viewport_rounding_px);
  length(out.geometry.panel_rounding_px, from.geometry.panel_rounding_px);
  length(out.geometry.control_rounding_px, from.geometry.control_rounding_px);
  length(out.geometry.sidebar_expanded_px, from.geometry.sidebar_expanded_px);
  length(out.geometry.sidebar_rail_px, from.geometry.sidebar_rail_px);
  length(out.geometry.compact_hover_delay_ms, from.geometry.compact_hover_delay_ms);
  length(out.geometry.density, from.geometry.density);

  color(out.colors.accent, from.colors.accent);
  color(out.colors.accent_hover, from.colors.accent_hover);
  color(out.colors.text_primary, from.colors.text_primary);
  color(out.colors.text_muted, from.colors.text_muted);
  color(out.colors.success, from.colors.success);
  color(out.colors.warning, from.colors.warning);
  color(out.colors.danger, from.colors.danger);
  color(out.colors.axis_x, from.colors.axis_x);
  color(out.colors.axis_y, from.colors.axis_y);
  color(out.colors.axis_z, from.colors.axis_z);
  for (size_t i = 0u; i < out.colors.chart.size(); ++i)
    color(out.colors.chart[i], from.colors.chart[i]);

  length(out.typography.base_size_px, from.typography.base_size_px);
  return out;
}

} // namespace mosaic::editor
