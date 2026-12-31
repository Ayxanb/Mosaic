#include <mosaic/platform/window.hpp>

#include <SDL3/SDL_error.h>
#include <SDL3/SDL_messagebox.h>

#include <string>

#include "../platform_log.hpp"

namespace mosaic::window {

bool ShowError(std::string_view title, std::string_view message) {
  if (!SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, std::string(title).c_str(),
                                std::string(message).c_str(), nullptr)) {
    MOSAIC_LOG_WARN(::mosaic::logcat::LogWindow, "Showing an error dialog failed: {}",
                    SDL_GetError());
    return false;
  }
  return true;
}

} /* namespace mosaic::window */
