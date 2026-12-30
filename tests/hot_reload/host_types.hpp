#pragma once

/* Types shared by the hot-reload test host and its test module. */

#include <mosaic/base/defines.hpp>
#include <mosaic/base/reflect.hpp>

namespace hot_test {

/* Stored by the host before the module loads. */
struct Score {
  mosaic::i64 total = 0;
};

/* Host types that only the module ever adds, so the module's code creates their storage. */
struct Marker {
  mosaic::i32 value = 7;
};
struct Flag {};

/* Never registered in the TypeRegistry. */
struct Stray {
  mosaic::i32 value = 3;
};

/* Provided on the App to steer the module. */
struct Controls {
  bool add_stray = false;
  mosaic::u32 fail_revision = 0;
  mosaic::u32 score_added = 0;
  mosaic::u32 unload_calls = 0;
  bool fail_unload = false;
  /* A pointer into the last loaded build, held outside the ECS binding. */
  mosaic::u32 (*revision)() noexcept = nullptr;
};

} /* namespace hot_test */

MOSAIC_REFLECT_BEGIN(hot_test::Score)
MOSAIC_REFLECT_FIELD(total)
MOSAIC_REFLECT_END()

MOSAIC_REFLECT_BEGIN(hot_test::Marker)
MOSAIC_REFLECT_FIELD(value)
MOSAIC_REFLECT_END()
