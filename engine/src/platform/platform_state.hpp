#pragma once

#include <mosaic/platform/platform.hpp>

namespace mosaic::platform::detail {

/// The one PlatformState, for the platform sources. Main thread only.
[[nodiscard]] PlatformState &State() noexcept;

} // namespace mosaic::platform::detail
