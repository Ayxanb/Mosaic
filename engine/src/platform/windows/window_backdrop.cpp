#include <mosaic/platform/window.hpp>

#include "win_internal.hpp"

#include <dwmapi.h>

namespace mosaic::window::internal {

namespace {

[[nodiscard]] bool SetMaterial(HWND window, DWM_SYSTEMBACKDROP_TYPE type) {
  return SUCCEEDED(DwmSetWindowAttribute(window, DWMWA_SYSTEMBACKDROP_TYPE, &type, sizeof(type)));
}

} /* namespace */

bool ApplyBackdropEffect(void *hwnd, BackdropEffect effect, bool dark) {
  const HWND window = static_cast<HWND>(hwnd);
  if (!window)
    return false;

  /* The material fills the window behind its transparent pixels without extending the frame over
     the client area, which would draw the system's title bar into a borderless window. */
  if (effect == BackdropEffect::None) {
    /* A system without the attribute has no material to remove. */
    (void)SetMaterial(window, DWMSBT_NONE);
  } else if (!SetMaterial(window, effect == BackdropEffect::Mica ? DWMSBT_MAINWINDOW
                                                                 : DWMSBT_TRANSIENTWINDOW)) {
    return false;
  }
  const BOOL dark_mode = dark ? TRUE : FALSE;
  (void)DwmSetWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark_mode, sizeof(dark_mode));
  return true;
}

} /* namespace mosaic::window::internal */
