/* Links the 2D module from an installed SDK and runs its CPU side; no window or device. */

#include <mosaic/ecs/world.hpp>
#include <mosaic/gfx_2d/renderer_2d.hpp>
#include <mosaic/ui/layout.hpp>

int main() {
  mosaic::ecs::World world;
  mosaic::gfx_2d::StepParticles2D(world, 1.0f / 60.0f);
  const auto ui =
      mosaic::ui::UpdateUILayoutAndButtons(world, {640.0f, 480.0f}, {0.0f, 0.0f}, false);
  return ui.clicked_count == 0u ? 0 : 1;
}
