/* Links the 3D module from an installed SDK and checks that the consumer's own shader was
   compiled; no window or device. Runs in the build directory. */

#include <filesystem>
#include <system_error>

#include <mosaic/gfx_3d/gpu_scene.hpp>

int main() {
  mosaic::gfx_3d::GpuScene scene;
  if (!scene.CreateMaterial({}))
    return 1;
  for (const char *output : {"shaders/consumer.vertex.spv", "shaders/consumer.fragment.spv"}) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(output, ec))
      return 2;
  }
  return 0;
}
