/* Creates and steps a physics world from an installed SDK. */

#include <mosaic/core/jobsystem.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/physics/scene.hpp>

int main() {
  mosaic::jobsystem::Initialize();
  int result = 0;
  {
    mosaic::ecs::World world;
    mosaic::physics::Scene scene;
    if (!scene.Initialize(1024u, 1)) {
      result = 1;
    } else {
      scene.StepFixed(world, 1.0f / 60.0f);
      scene.Shutdown();
    }
  }
  mosaic::jobsystem::Shutdown();
  return result;
}
