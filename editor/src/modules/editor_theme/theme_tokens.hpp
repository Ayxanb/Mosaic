#pragma once

#include <array>
#include <string>

#include <glm/vec4.hpp>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/json.hpp>

namespace mosaic::editor {

inline constexpr f32 kLightCycleSeconds = 150.0f;
/// How far a light of intensity 1 moves the color under its middle towards its own.
inline constexpr f32 kLightStrength = 0.34f;

enum class ThemePolarity : u8 { Dark, Light };
enum class OsBackdrop : u8 { None, Acrylic, Mica };

/// Colors that tell the series of a chart apart, first ones first.
using ChartColors = std::array<glm::vec4, 8>;
/// Neighbors in these orders stay apart for every kind of color vision.
[[nodiscard]] ChartColors DefaultChartColors(ThemePolarity polarity);

/// A gradient of two or three evenly spaced stops.
struct ThemeGradient {
  std::array<glm::vec4, 3> stops{};
  u32 count = 0u;
  bool operator==(const ThemeGradient &) const = default;
};

/// The values of a theme file. Colors are sRGB-encoded, 0 to 1, with straight alpha. Lengths are
/// pixels at a UI scale of 1.
struct ThemeTokens {
  struct Backdrop {
    OsBackdrop os_effect = OsBackdrop::None;
    f32 tint_opacity = 0.48f; ///< Opacity of the gradient over the system backdrop.
    f32 gradient_angle_deg = 135.0f;
    ThemeGradient gradient{};
    f32 noise_grain = 0.015f; ///< Peak brightness change of the grain.
    bool grey_out_inactive = true;
    /// A dark theme gives way to the gradient of the workspace. Optional in the file.
    bool workspace_gradients = true;
    /// Lights that drift slowly over the gradient. All three are optional in the file; without
    /// colors of their own the lights have the accents.
    ThemeGradient lights{};
    f32 light_intensity = 0.35f; ///< 0 draws none.
    f32 light_speed = 1.0f;      ///< 0 keeps them still, 1 takes kLightCycleSeconds for a round.
    bool operator==(const Backdrop &) const = default;
  };
  struct GlassOverlays {
    f32 blur_radius_px = 14.0f;
    glm::vec4 surface{};
    glm::vec4 border{};
    bool operator==(const GlassOverlays &) const = default;
  };
  struct Geometry {
    f32 content_gap_px = 8.0f;
    f32 viewport_rounding_px = 10.0f;
    f32 panel_rounding_px = 8.0f;
    f32 control_rounding_px = 6.0f;
    f32 sidebar_expanded_px = 248.0f;
    f32 sidebar_rail_px = 54.0f;
    f32 compact_hover_delay_ms = 600.0f;
    /// Times the usual room in and between controls. Optional in the file.
    f32 density = 1.0f;
    bool operator==(const Geometry &) const = default;
  };
  struct Colors {
    glm::vec4 accent{};
    glm::vec4 accent_hover{};
    glm::vec4 text_primary{};
    glm::vec4 text_muted{};
    glm::vec4 success{};
    glm::vec4 warning{};
    glm::vec4 danger{};
    /// Of the grid, the handles and the view cube. These and the chart colors are optional in the
    /// file; X and Y are then danger and success.
    glm::vec4 axis_x{};
    glm::vec4 axis_y{};
    glm::vec4 axis_z{89.0f / 255.0f, 143.0f / 255.0f, 242.0f / 255.0f, 1.0f};
    ChartColors chart{};
    bool operator==(const Colors &) const = default;
  };
  /// Font paths are virtual paths in the editor's content.
  struct Typography {
    std::string ui_font{};
    std::string ui_font_bold{};
    std::string mono_font{};
    std::string icon_font{};
    f32 base_size_px = 14.5f;
    bool operator==(const Typography &) const = default;
  };

  std::string name{};
  ThemePolarity polarity = ThemePolarity::Dark;
  Backdrop backdrop{};
  GlassOverlays glass_overlays{};
  Geometry geometry{};
  Colors colors{};
  Typography typography{};
  bool operator==(const ThemeTokens &) const = default;
};

/// Reads a theme document of schema_version 1. Colors are "#RRGGBB", "#RRGGBBAA" or [r, g, b, a]
/// with 0 to 255 color and 0 to 1 alpha. Fails with ParseFailure, naming the offending key, on a
/// missing or unknown key, a wrong type or a value out of range.
[[nodiscard]] Result<ThemeTokens> ParseThemeTokens(JsonView document);
/// The document ParseThemeTokens reads back to equal tokens, up to 8-bit color rounding.
[[nodiscard]] JsonValue WriteThemeTokens(const ThemeTokens &tokens);

/// Blends every color and length from `from` (t = 0) to `to` (t = 1). Names, fonts, enums and flags
/// are those of `to`. A two-stop gradient gains the matching third stop first.
[[nodiscard]] ThemeTokens LerpThemeTokens(const ThemeTokens &from, const ThemeTokens &to, f32 t);

} // namespace mosaic::editor
