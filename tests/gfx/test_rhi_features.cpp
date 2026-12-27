/* Views, fills, depth/stencil operations and placed resources, including the
 * misuse the Null backend must reject exactly as Vulkan would. */
#include <doctest.h>

#include <array>
#include <cstring>
#include <memory>

#include <mosaic/rhi/rhi_device.hpp>

#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL

namespace {

using namespace mosaic;
using namespace mosaic::rhi;

/* Validation stays off: the Null backend validates regardless. */
std::unique_ptr<RhiDevice> Device() {
  auto device = RhiDevice::Create({});
  REQUIRE(device.has_value());
  return std::move(*device);
}

CommandEncoder Commands(RhiDevice &rhi) {
  auto encoder = rhi.BeginCommands(QueueType::Graphics);
  REQUIRE(encoder.has_value());
  return std::move(*encoder);
}

constexpr TextureDesc kMipChain{.format = Format::R8G8B8A8_UNORM,
                                .width = 32u,
                                .height = 32u,
                                .mip_levels = 4u,
                                .array_layers = 2u,
                                .usage = TextureUsage::Sampled | TextureUsage::Storage};

TEST_CASE("Texture views own bindless slots and reject out-of-range descriptions") {
  auto device = Device();
  auto &rhi = *device;
  const auto texture = rhi.CreateTexture(kMipChain);
  REQUIRE(texture.has_value());

  const auto mip = rhi.CreateTextureView({.texture = *texture, .first_mip = 2u, .storage = true});
  REQUIRE(mip.has_value());
  const auto sampled = rhi.GetBindlessIndex(*mip, DescriptorTable::SampledImage);
  const auto storage = rhi.GetBindlessIndex(*mip, DescriptorTable::StorageImage);
  REQUIRE(sampled.has_value());
  REQUIRE(storage.has_value());
  CHECK(*sampled != *rhi.GetBindlessIndex(*texture, DescriptorTable::SampledImage));
  CHECK(*storage != *rhi.GetBindlessIndex(*texture, DescriptorTable::StorageImage));
  CHECK_FALSE(rhi.GetBindlessIndex(*mip, DescriptorTable::StorageBuffer).has_value());

  CHECK(
      rhi.CreateTextureView({.texture = *texture, .mip_count = Remaining, .layer_count = Remaining})
          .has_value());

  const std::array<TextureViewDesc, 8> rejected{{
      {.texture = *texture, .first_mip = 4u},
      {.texture = *texture, .first_mip = 3u, .mip_count = 2u},
      {.texture = *texture, .first_layer = 2u},
      {.texture = *texture, .layer_count = 0u},
      {.texture = *texture, .aspect = ImageAspect::Depth},
      {.texture = *texture, .sampled = false},
      {.texture = *texture, .mip_count = 2u, .storage = true},
      {.texture = *texture, .cube = true},
  }};
  for (const auto &desc : rejected)
    CHECK_FALSE(rhi.CreateTextureView(desc).has_value());

  const auto sampled_only =
      rhi.CreateTexture({.format = Format::R8G8B8A8_UNORM, .usage = TextureUsage::Sampled});
  REQUIRE(sampled_only.has_value());
  CHECK_FALSE(rhi.CreateTextureView({.texture = *sampled_only, .storage = true}).has_value());
  CHECK_FALSE(rhi.CreateTextureView({.texture = TextureHandle{}}).has_value());
}

TEST_CASE("Texture views die with their texture and stale view handles are detected") {
  auto device = Device();
  auto &rhi = *device;
  const auto texture = rhi.CreateTexture(kMipChain);
  REQUIRE(texture.has_value());
  const auto first = rhi.CreateTextureView({.texture = *texture});
  const auto second = rhi.CreateTextureView({.texture = *texture, .first_mip = 1u});
  REQUIRE(first.has_value());
  REQUIRE(second.has_value());

  REQUIRE(rhi.Destroy(*first).has_value());
  CHECK_FALSE(rhi.Destroy(*first).has_value());
  CHECK_FALSE(rhi.GetBindlessIndex(*first, DescriptorTable::SampledImage).has_value());

  REQUIRE(rhi.Destroy(*texture).has_value());
  CHECK_FALSE(rhi.Destroy(*second).has_value());
  CHECK_FALSE(rhi.GetBindlessIndex(*second, DescriptorTable::SampledImage).has_value());
  auto encoder = Commands(rhi);
  CHECK_FALSE(encoder.UseResource(*second).has_value());
}

TEST_CASE("A destroyed view keeps its slot and texture until recordings finish") {
  auto device = Device();
  auto &rhi = *device;
  const u64 baseline = rhi.QueryMemoryBudget().device_used_bytes;
  const auto texture = rhi.CreateTexture(kMipChain);
  REQUIRE(texture.has_value());
  const auto view = rhi.CreateTextureView({.texture = *texture});
  REQUIRE(view.has_value());
  const auto slot = rhi.GetBindlessIndex(*view, DescriptorTable::SampledImage);
  REQUIRE(slot.has_value());

  auto encoder = Commands(rhi);
  REQUIRE(encoder.UseResource(*view).has_value());
  REQUIRE(rhi.Destroy(*texture).has_value());
  REQUIRE(rhi.CollectGarbage().has_value());
  CHECK(rhi.QueryMemoryBudget().device_used_bytes > baseline);

  REQUIRE(rhi.Submit(std::move(encoder)).has_value());
  REQUIRE(rhi.CollectGarbage().has_value());
  CHECK(rhi.QueryMemoryBudget().device_used_bytes == baseline);
}

TEST_CASE("FillBuffer writes whole words and rejects bad ranges and usage") {
  auto device = Device();
  auto &rhi = *device;
  const auto buffer = rhi.CreateBuffer(
      {.size = 22u, .usage = BufferUsage::TransferDestination, .memory = MemoryAccess::Readback});
  const auto vertex = rhi.CreateBuffer({.size = 16u, .usage = BufferUsage::Vertex});
  REQUIRE(buffer.has_value());
  REQUIRE(vertex.has_value());
  {
    auto mapped = rhi.MapBuffer(*buffer);
    REQUIRE(mapped.has_value());
    std::memset(mapped->data(), 0, mapped->size());
  }

  auto encoder = Commands(rhi);
  CHECK_FALSE(encoder.FillBuffer(*buffer, 2u, 4u, 1u).has_value());
  CHECK_FALSE(encoder.FillBuffer(*buffer, 0u, 6u, 1u).has_value());
  CHECK_FALSE(encoder.FillBuffer(*buffer, 0u, 0u, 1u).has_value());
  CHECK_FALSE(encoder.FillBuffer(*buffer, 20u, WholeSize, 1u).has_value());
  CHECK_FALSE(encoder.FillBuffer(*buffer, 8u, 16u, 1u).has_value());
  CHECK_FALSE(encoder.FillBuffer(*vertex, 0u, 4u, 1u).has_value());
  REQUIRE(encoder.FillBuffer(*buffer, 4u, WholeSize, 0x5A5A5A5Au).has_value());
  REQUIRE(rhi.Submit(std::move(encoder)).has_value());

  auto mapped = rhi.MapBuffer(*buffer);
  REQUIRE(mapped.has_value());
  CHECK((*mapped)[3] == std::byte{0});
  CHECK((*mapped)[4] == std::byte{0x5A});
  CHECK((*mapped)[19] == std::byte{0x5A});
  CHECK((*mapped)[20] == std::byte{0});
}

TEST_CASE("Stencil operations and MIN/MAX depth resolve are validated") {
  auto device = Device();
  auto &rhi = *device;
  CHECK(rhi.GetCaps().depth_resolve_min);
  CHECK(rhi.GetCaps().depth_resolve_max);

  const auto target = [&](Format format, u32 samples, TextureUsage usage) {
    const auto texture = rhi.CreateTexture(
        {.format = format, .width = 8u, .height = 8u, .samples = samples, .usage = usage});
    REQUIRE(texture.has_value());
    return *texture;
  };
  const auto depth_usage = TextureUsage::DepthStencilAttachment;
  const auto depth_ms = target(Format::D32_FLOAT_S8_UINT, 4u, depth_usage);
  const auto depth_resolved = target(Format::D32_FLOAT_S8_UINT, 1u, depth_usage);
  const auto depth_only = target(Format::D32_FLOAT, 1u, depth_usage);
  const auto color = target(Format::R8G8B8A8_UNORM, 1u, TextureUsage::ColorAttachment);

  auto encoder = Commands(rhi);
  const auto begin = [&](const RenderingAttachment *depth, const RenderingAttachment *color_att) {
    RenderingDesc desc{.width = 8u, .height = 8u, .depth_stencil = depth};
    if (color_att)
      desc.colors = {color_att, 1u};
    auto result = encoder.BeginRendering(desc);
    if (result)
      REQUIRE(encoder.EndRendering().has_value());
    return result.has_value();
  };

  RenderingAttachment depth{.texture = depth_ms,
                            .layout = ImageLayout::DepthStencilAttachment,
                            .load = LoadOp::CLEAR,
                            .store = StoreOp::DONT_CARE,
                            .resolve_texture = depth_resolved,
                            .resolve_layout = ImageLayout::DepthStencilAttachment,
                            .stencil_load = LoadOp::DONT_CARE,
                            .stencil_store = StoreOp::STORE,
                            .depth_resolve = DepthResolveMode::Min};
  CHECK(begin(&depth, nullptr));
  depth.depth_resolve = DepthResolveMode::Max;
  CHECK(begin(&depth, nullptr));
  depth.resolve_texture = {};
  CHECK_FALSE(begin(&depth, nullptr));

  RenderingAttachment no_stencil{.texture = depth_only,
                                 .layout = ImageLayout::DepthStencilAttachment,
                                 .stencil_load = LoadOp::CLEAR};
  CHECK_FALSE(begin(&no_stencil, nullptr));

  RenderingAttachment wrong_color{.texture = color, .depth_resolve = DepthResolveMode::Min};
  CHECK_FALSE(begin(nullptr, &wrong_color));
}

TEST_CASE("Placed textures alias one transient heap and outlive its handle") {
  auto device = Device();
  auto &rhi = *device;
  const TextureDesc desc{.format = Format::R8G8B8A8_UNORM,
                         .width = 8u,
                         .height = 8u,
                         .mip_levels = 2u,
                         .usage = TextureUsage::ColorAttachment | TextureUsage::TransferSource |
                                  TextureUsage::TransferDestination};
  const auto requirements = rhi.GetTextureMemoryRequirements(desc);
  REQUIRE(requirements.has_value());
  const TransientHeapDesc heap_desc{.size = requirements->size,
                                    .alignment = requirements->alignment,
                                    .memory_types = requirements->memory_types,
                                    .allocation_class = requirements->allocation_class,
                                    .heap_kind = requirements->heap_kind};
  TransientHeapDesc host = heap_desc;
  host.heap_kind = HeapKind::Upload;
  CHECK_FALSE(rhi.CreateTransientHeap(host).has_value());

  const u64 baseline = rhi.QueryMemoryBudget().device_used_bytes;
  const auto heap = rhi.CreateTransientHeap(heap_desc);
  REQUIRE(heap.has_value());
  CHECK_FALSE(rhi.CreatePlacedTexture(desc, {*heap, requirements->alignment}).has_value());
  const auto a = rhi.CreatePlacedTexture(desc, {*heap, 0u});
  const auto b = rhi.CreatePlacedTexture(desc, {*heap, 0u});
  REQUIRE(a.has_value());
  REQUIRE(b.has_value());

  const TextureRegion mip0{.width = 8u, .height = 8u};
  const TextureRegion mip1{.mip = 1u, .width = 4u, .height = 4u};
  auto encoder = Commands(rhi);
  /* Mips of one placed texture do not alias each other; two textures do. */
  CHECK(encoder
            .BlitTexture(*a, ImageLayout::TransferSource, *a, ImageLayout::TransferDestination,
                         mip0, mip1)
            .has_value());
  CHECK_FALSE(encoder
                  .CopyTexture(*a, ImageLayout::TransferSource, *b,
                               ImageLayout::TransferDestination, mip0, mip0)
                  .has_value());
  REQUIRE(rhi.Submit(std::move(encoder)).has_value());

  REQUIRE(rhi.Destroy(*heap).has_value());
  CHECK_FALSE(rhi.CreatePlacedTexture(desc, {*heap, 0u}).has_value());
  REQUIRE(rhi.CollectGarbage().has_value());
  CHECK(rhi.QueryMemoryBudget().device_used_bytes > baseline);
  REQUIRE(rhi.Destroy(*a).has_value());
  REQUIRE(rhi.Destroy(*b).has_value());
  REQUIRE(rhi.CollectGarbage().has_value());
  CHECK(rhi.QueryMemoryBudget().device_used_bytes == baseline);
}

} /* namespace */

#endif
