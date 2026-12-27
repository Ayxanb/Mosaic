#pragma once

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

namespace mosaic::rhi {
class IRhiCommandSink;
} // namespace mosaic::rhi

namespace mosaic::gfx {

using ::mosaic::Error;
using ::mosaic::ErrorCategory;
using ::mosaic::Result;
using ::mosaic::VoidResult;

constexpr u32 kSpirvMagic = 0x07230203u;

/// State shared by the passes of one FrameGraph::Execute. rhi_sink may be null, in which case the
/// graph records no barriers or pass boundaries.
struct PassContext {
  u64 frame_index = 0;
  u32 viewport_width = 0;
  u32 viewport_height = 0;
  u32 draw_calls = 0;
  rhi::IRhiCommandSink *rhi_sink = nullptr;
  /// Set by the graph while a pass callback runs: the graph has already begun the pass.
  bool graph_owns_pass = false;
};

} // namespace mosaic::gfx
