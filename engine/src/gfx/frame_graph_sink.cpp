#include <mosaic/gfx/frame_graph_sink.hpp>

#include <utility>

namespace mosaic::gfx {

namespace {

[[nodiscard]] rhi::AccessFlags SanitizeTextureAccess(rhi::PipelineStage stage,
                                                     rhi::AccessFlags access,
                                                     rhi::ImageLayout layout) noexcept {
  if (stage == rhi::PipelineStage::None) {
    return rhi::AccessFlags::None;
  }
  const u64 sbits = static_cast<u64>(stage);
  u64 abits = static_cast<u64>(access);
  if (layout == rhi::ImageLayout::ShaderReadOnly ||
      layout == rhi::ImageLayout::DepthStencilReadOnly) {
    abits &= ~static_cast<u64>(rhi::AccessFlags::ShaderWrite);
  }
  const u64 shader_stages =
      static_cast<u64>(rhi::PipelineStage::VertexShader | rhi::PipelineStage::FragmentShader |
                       rhi::PipelineStage::Compute | rhi::PipelineStage::AllGraphics |
                       rhi::PipelineStage::AllCommands);
  if ((sbits & shader_stages) != 0ull) {
    return static_cast<rhi::AccessFlags>(abits);
  }
  const u64 sr = static_cast<u64>(rhi::AccessFlags::ShaderRead);
  const u64 sw = static_cast<u64>(rhi::AccessFlags::ShaderWrite);
  if ((abits & sr) != 0ull) {
    abits &= ~sr;
    if ((sbits & static_cast<u64>(rhi::PipelineStage::DepthStencil)) != 0ull ||
        layout == rhi::ImageLayout::DepthStencilAttachment ||
        layout == rhi::ImageLayout::DepthStencilReadOnly) {
      abits |= static_cast<u64>(rhi::AccessFlags::DepthStencilRead);
    } else if ((sbits & static_cast<u64>(rhi::PipelineStage::ColorOutput)) != 0ull ||
               layout == rhi::ImageLayout::ColorAttachment) {
      abits |= static_cast<u64>(rhi::AccessFlags::ColorRead);
    } else if ((sbits & static_cast<u64>(rhi::PipelineStage::Transfer)) != 0ull) {
      abits |= static_cast<u64>(rhi::AccessFlags::TransferRead);
    }
  }
  if ((abits & sw) != 0ull) {
    abits &= ~sw;
    if ((sbits & static_cast<u64>(rhi::PipelineStage::DepthStencil)) != 0ull ||
        layout == rhi::ImageLayout::DepthStencilAttachment) {
      abits |= static_cast<u64>(rhi::AccessFlags::DepthStencilWrite);
    } else if ((sbits & static_cast<u64>(rhi::PipelineStage::ColorOutput)) != 0ull ||
               layout == rhi::ImageLayout::ColorAttachment) {
      abits |= static_cast<u64>(rhi::AccessFlags::ColorWrite);
    } else if ((sbits & static_cast<u64>(rhi::PipelineStage::Transfer)) != 0ull) {
      abits |= static_cast<u64>(rhi::AccessFlags::TransferWrite);
    }
  }
  return static_cast<rhi::AccessFlags>(abits);
}

} /* namespace */

void FrameGraphSink::Reset(rhi::CommandEncoder *encoder) noexcept {
  encoder_ = encoder;
  textures_.clear();
  buffers_.clear();
  pending_tex_.clear();
  pending_buf_.clear();
  last_flushed_tex_.clear();
  last_flushed_buf_.clear();
  pending_mem_.clear();
  last_flushed_mem_.clear();
  label_count_ = 0u;
  label_open_ = false;
  tex_barrier_count_ = 0u;
  buf_barrier_count_ = 0u;
  last_error_ = {};
}

void FrameGraphSink::BindTexture(u32 resource_id, rhi::TextureHandle texture, bool is_depth,
                                 bool has_stencil) {
  if (resource_id >= textures_.size()) {
    textures_.resize(static_cast<size_t>(resource_id) + 1u);
  }
  textures_[resource_id] = BoundTexture{
      .handle = texture,
      .is_depth = is_depth,
      .has_stencil = has_stencil,
  };
}

void FrameGraphSink::BindBuffer(u32 resource_id, rhi::BufferHandle buffer, bool is_indirect) {
  if (resource_id >= buffers_.size()) {
    buffers_.resize(static_cast<size_t>(resource_id) + 1u);
  }
  buffers_[resource_id] = BoundBuffer{
      .handle = buffer,
      .is_indirect = is_indirect,
  };
}

void FrameGraphSink::ClearBindings() noexcept {
  textures_.clear();
  buffers_.clear();
}

void FrameGraphSink::EmitTextureBarrier(const rhi::TextureBarrierDesc &desc) {
  if (desc.resource_id >= textures_.size() || !textures_[desc.resource_id].handle) {
    return;
  }
  const BoundTexture &bt = textures_[desc.resource_id];
  auto resolve_layout = [](rhi::ImageLayout layout, bool is_depth) noexcept -> rhi::ImageLayout {
    if (is_depth && layout == rhi::ImageLayout::ShaderReadOnly) {
      return rhi::ImageLayout::DepthStencilReadOnly;
    }
    return layout;
  };
  auto expand_attachment_access = [](rhi::AccessFlags access) noexcept -> rhi::AccessFlags {
    rhi::AccessFlags out = access;
    if ((static_cast<u64>(out) & static_cast<u64>(rhi::AccessFlags::ColorWrite)) != 0ull) {
      out |= rhi::AccessFlags::ColorRead;
    }
    if ((static_cast<u64>(out) & static_cast<u64>(rhi::AccessFlags::DepthStencilWrite)) != 0ull) {
      out |= rhi::AccessFlags::DepthStencilRead;
    }
    return out;
  };

  const rhi::ImageLayout old_l = resolve_layout(desc.old_layout, bt.is_depth);
  const rhi::ImageLayout new_l = resolve_layout(desc.new_layout, bt.is_depth);
  if (old_l == new_l && desc.src_access == rhi::AccessFlags::None &&
      desc.dst_access == rhi::AccessFlags::None) {
    return;
  }

  rhi::PipelineStage before_stage = desc.src_stage;
  rhi::AccessFlags before_access = expand_attachment_access(desc.src_access);
  if (old_l == rhi::ImageLayout::Undefined && before_stage == rhi::PipelineStage::None) {
    before_stage = bt.is_depth ? (rhi::PipelineStage::DepthStencil |
                                  rhi::PipelineStage::FragmentShader | rhi::PipelineStage::Compute)
                               : (rhi::PipelineStage::ColorOutput |
                                  rhi::PipelineStage::FragmentShader | rhi::PipelineStage::Compute);
    before_access = rhi::AccessFlags::None;
  }

  rhi::PipelineStage after_stage = desc.dst_stage;
  rhi::AccessFlags after_access = expand_attachment_access(desc.dst_access);
  if (new_l == rhi::ImageLayout::Present) {
    after_stage = rhi::PipelineStage::None;
    after_access = rhi::AccessFlags::None;
  }

  before_access = SanitizeTextureAccess(before_stage, before_access, old_l);
  after_access = SanitizeTextureAccess(after_stage, after_access, new_l);

  rhi::ImageAspect aspects = bt.is_depth ? rhi::ImageAspect::Depth : rhi::ImageAspect::Color;
  if (bt.is_depth && bt.has_stencil) {
    aspects = aspects | rhi::ImageAspect::Stencil;
  }

  if (desc.aliasing) {
    pending_mem_.push_back({{before_stage, before_access}, {after_stage, after_access}});
  }

  pending_tex_.push_back(rhi::TextureBarrier{
      .texture = bt.handle,
      .before = {before_stage, before_access},
      .after = {after_stage, after_access},
      .old_layout = old_l,
      .new_layout = new_l,
      .range =
          {
              .aspects = aspects,
              .first_mip = desc.base_mip,
              .mip_count = (desc.mip_count == 0xFFFFu || desc.mip_count == 0u)
                               ? rhi::Remaining
                               : static_cast<u32>(desc.mip_count),
              .first_layer = desc.base_layer,
              .layer_count = (desc.layer_count == 0xFFFFu || desc.layer_count == 0u)
                                 ? rhi::Remaining
                                 : static_cast<u32>(desc.layer_count),
          },
  });
}

void FrameGraphSink::EmitBufferBarrier(const rhi::BufferBarrierDesc &desc) {
  if (desc.resource_id >= buffers_.size() || !buffers_[desc.resource_id].handle) {
    return;
  }
  const BoundBuffer &bb = buffers_[desc.resource_id];
  rhi::PipelineStage before_stage = desc.src_stage;
  rhi::AccessFlags before_access = desc.src_access;
  rhi::PipelineStage after_stage = desc.dst_stage;
  rhi::AccessFlags after_access = desc.dst_access;

  const u64 sr_bit = static_cast<u64>(rhi::AccessFlags::ShaderRead);
  if (bb.is_indirect) {
    if ((static_cast<u64>(desc.src_access) & sr_bit) != 0ull) {
      before_stage |= rhi::PipelineStage::Indirect;
      before_access |= rhi::AccessFlags::IndirectRead;
    }
    if ((static_cast<u64>(desc.dst_access) & sr_bit) != 0ull) {
      after_stage |= rhi::PipelineStage::Indirect;
      after_access |= rhi::AccessFlags::IndirectRead;
    }
  }

  if (desc.aliasing) {
    pending_mem_.push_back({{before_stage, before_access}, {after_stage, after_access}});
  }

  pending_buf_.push_back(rhi::BufferBarrier{
      .buffer = bb.handle,
      .before = {before_stage, before_access},
      .after = {after_stage, after_access},
      .offset = desc.offset,
      .size = desc.size,
  });
}

void FrameGraphSink::FlushPendingBarriers() {
  if (pending_tex_.empty() && pending_buf_.empty()) {
    return;
  }
  last_flushed_tex_.assign(pending_tex_.begin(), pending_tex_.end());
  last_flushed_buf_.assign(pending_buf_.begin(), pending_buf_.end());
  last_flushed_mem_.assign(pending_mem_.begin(), pending_mem_.end());
  tex_barrier_count_ += static_cast<u32>(pending_tex_.size());
  buf_barrier_count_ += static_cast<u32>(pending_buf_.size());

  if (encoder_ != nullptr) {
    rhi::Barriers b{};
    b.memory = pending_mem_;
    b.textures = pending_tex_;
    b.buffers = pending_buf_;
    if (auto res = encoder_->Barrier(b); !res && last_error_) {
      last_error_ = std::move(res);
    }
  }

  pending_tex_.clear();
  pending_buf_.clear();
  pending_mem_.clear();
}

void FrameGraphSink::BeginPass(std::string_view name, rhi::QueueType,
                               std::span<const rhi::PassAttachmentDesc>) {
  FlushPendingBarriers();
  if (encoder_ == nullptr) {
    return;
  }
  if (auto res = encoder_->BeginDebugLabel(name)) {
    label_open_ = true;
    ++label_count_;
  } else if (last_error_) {
    last_error_ = std::move(res);
  }
}

void FrameGraphSink::EndPass() {
  if (!label_open_) {
    return;
  }
  label_open_ = false;
  if (auto res = encoder_->EndDebugLabel(); !res && last_error_) {
    last_error_ = std::move(res);
  }
}

VoidResult FrameGraphSink::FinishFrame() {
  FlushPendingBarriers();
  return last_error_;
}

void FrameGraphSink::AbortFrame() {
  pending_tex_.clear();
  pending_buf_.clear();
  pending_mem_.clear();
}

} /* namespace mosaic::gfx */
