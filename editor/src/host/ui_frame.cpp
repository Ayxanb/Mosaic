#include "host/ui_frame.hpp"

#include <algorithm>

namespace mosaic::editor {

ImTextureID UiFrame::Texture(gfx::GraphHandle handle) {
  const u32 slot = graph_.BindlessSlot(handle);
  if (slot == 0u)
    return ImTextureID_Invalid;
  if (std::ranges::find(sampled_, handle) == sampled_.end())
    sampled_.push_back(handle);
  return static_cast<ImTextureID>(slot);
}

} // namespace mosaic::editor
