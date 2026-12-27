#include <mosaic/core/module_id.hpp>

namespace mosaic {

static thread_local ModuleId g_current_module = 0;

ModuleId SetCurrentModuleId(ModuleId id) noexcept {
  const ModuleId prev = g_current_module;
  g_current_module = id;
  return prev;
}

ModuleId CurrentModuleId() noexcept { return g_current_module; }

} /* namespace mosaic */
