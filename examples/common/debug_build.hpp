#pragma once

/// True in debug builds only, for checks that a released game should not pay for.
#ifdef NDEBUG
inline constexpr bool kDebugBuild = false;
#else
inline constexpr bool kDebugBuild = true;
#endif
