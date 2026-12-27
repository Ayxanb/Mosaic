#include <mosaic/app/app.hpp>
int main() {
  mosaic::AppConfig cfg{};
  cfg.serial_mode = true;
  auto app = mosaic::App::Create(cfg);
  if (!app || !app->MainSchedule().Compile())
    return 1;
  if (!app->StepFixed(1.0 / 60.0))
    return 2;
  return app->Shutdown() ? 0 : 3;
}
