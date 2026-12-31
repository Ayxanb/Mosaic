#include <cstddef>
#include <cstdint>
#include <span>

#include <mosaic/input/actions.hpp>

#include "fuzz_mutator.hpp"
#include "fuzz_temp_file.hpp"

namespace {

void FuzzBindingsBytes(std::span<const std::uint8_t> bytes) {
  static const mosaic::fuzz::TempDir dir;
  mosaic::input::ActionMap map;
  if (map.LoadBindings(dir.Write("bindings.json", bytes)))
    (void)map.SaveBindings(dir.Path() / "saved.json");
}

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  FuzzBindingsBytes(std::span<const std::uint8_t>(data, size));
#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
  mosaic::fuzz::RunTextCorpusOnce(
      0x42494E44494E4753ull,
      {R"({"version":1,"actions":[{"name":"jump","keys":[{"key":"Space","modifiers":["Shift"]}],"mouse_buttons":["Left"],"gamepad_buttons":["A"]}],"axes":[{"name":"move","keys":[{"positive":"D","negative":"A"}],"gamepad_axes":[{"axis":"LeftX","scale":1}],"mouse_axes":[{"axis":"MouseDeltaX","scale":0.1,"invert":true}]}]})",
       R"({"version":2})"},
      320u, FuzzBindingsBytes);
#endif
  return 0;
}
