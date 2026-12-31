#pragma once

#include <array>
#include <string_view>

#include "scene_view/view_settings.hpp"

namespace mosaic::editor {

/// The sun and the sky colors of an hour from 0 to 24, on a day whose sun rises at 6 toward +X and
/// is highest at noon toward +Z. At night the moon stands in for the sun. Exposure is left at 1.
[[nodiscard]] EnvironmentSettings TimeOfDay(f32 hour) noexcept;

/// An overcast noon: a gray sky and a weak sun.
[[nodiscard]] EnvironmentSettings Overcast() noexcept;

struct EnvironmentPreset {
  std::string_view id{};    ///< Suffix of the command that applies it.
  std::string_view title{}; ///< Also the label of its button.
  f32 hour = 12.0f;
  bool overcast = false;

  [[nodiscard]] EnvironmentSettings Make() const noexcept {
    return overcast ? Overcast() : TimeOfDay(hour);
  }
};

inline constexpr std::array<EnvironmentPreset, 5> kEnvironmentPresets{{
    {"morning", "Morning", 7.5f},
    {"noon", "Noon", 12.0f},
    {"golden_hour", "Golden Hour", 17.5f},
    {"overcast", "Overcast", 12.0f, true},
    {"night", "Night", 23.0f},
}};

} // namespace mosaic::editor
