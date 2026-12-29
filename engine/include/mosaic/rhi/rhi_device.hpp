#pragma once

#include <array>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <mosaic/base/error.hpp>
#include <mosaic/platform/window.hpp>
#include <mosaic/rhi/types.hpp>

namespace mosaic::rhi {

enum class ResourceKind : u8 {
  Buffer = 1,
  Texture,
  Sampler,
  Shader,
  Pipeline,
  Swapchain,
  MemoryHeap,
  TextureView
};

/// Opaque typed handle to a device resource; zero is the null handle. It encodes the slot, its
/// generation, the owning device and the kind, so a stale, foreign or mistyped handle is rejected
/// with InvalidArgument instead of reaching another resource.
template <ResourceKind Kind> class ResourceHandle {
public:
  constexpr ResourceHandle() = default;
  static constexpr ResourceHandle FromBits(u64 bits) noexcept { return ResourceHandle(bits); }
  constexpr u64 Bits() const noexcept { return bits_; }
  constexpr explicit operator bool() const noexcept { return bits_ != 0; }
  constexpr bool operator==(const ResourceHandle &) const noexcept = default;

private:
  explicit constexpr ResourceHandle(u64 bits) : bits_(bits) {}
  u64 bits_ = 0;
};

using BufferHandle = ResourceHandle<ResourceKind::Buffer>;
using TextureHandle = ResourceHandle<ResourceKind::Texture>;
using SamplerHandle = ResourceHandle<ResourceKind::Sampler>;
using ShaderHandle = ResourceHandle<ResourceKind::Shader>;
using PipelineHandle = ResourceHandle<ResourceKind::Pipeline>;
using SwapchainHandle = ResourceHandle<ResourceKind::Swapchain>;
using MemoryHeapHandle = ResourceHandle<ResourceKind::MemoryHeap>;
using TextureViewHandle = ResourceHandle<ResourceKind::TextureView>;

/// An RHI handle bundled with its bindless table index or indices. Index 0 is never allocated and
/// means "none".
struct BoundBuffer {
  BufferHandle handle{};
  u32 slot = 0u;
  [[nodiscard]] constexpr bool IsValid() const noexcept {
    return static_cast<bool>(handle) && slot != 0u;
  }
  [[nodiscard]] constexpr explicit operator bool() const noexcept { return IsValid(); }
  constexpr bool operator==(const BoundBuffer &) const noexcept = default;
};
struct BoundTexture {
  TextureHandle handle{};
  u32 sampled_slot = 0u;
  u32 storage_slot = 0u;
  [[nodiscard]] constexpr bool IsValid() const noexcept { return static_cast<bool>(handle); }
  [[nodiscard]] constexpr explicit operator bool() const noexcept { return IsValid(); }
  constexpr bool operator==(const BoundTexture &) const noexcept = default;
};
struct BoundSampler {
  SamplerHandle handle{};
  u32 slot = 0u;
  [[nodiscard]] constexpr bool IsValid() const noexcept {
    return static_cast<bool>(handle) && slot != 0u;
  }
  [[nodiscard]] constexpr explicit operator bool() const noexcept { return IsValid(); }
  constexpr bool operator==(const BoundSampler &) const noexcept = default;
};

/// Queue classes. A device may back several with one hardware queue; see RhiDevice::SameQueue.
enum class QueueType : u8 { Graphics, Compute, Transfer };
/// Device is GPU-only memory; Upload (CPU writes) and Readback (CPU reads) are host visible and can
/// be mapped.
enum class MemoryAccess : u8 { Device, Upload, Readback };
enum class MemoryClass : u8 { Buffer, OptimalImage };
enum class HeapKind : u8 { GpuOnly, Upload, Readback, RenderTargetTransient };
enum class BufferUsage : u32 {
  None = 0,
  TransferSource = 1,
  TransferDestination = 2,
  Vertex = 4,
  Index = 8,
  Indirect = 16,
  Uniform = 32,
  Storage = 64,
  DeviceAddress = 128
};
MOSAIC_ENUM_CLASS_BITWISE_OPERATORS(BufferUsage);
enum class TextureUsage : u32 {
  None = 0,
  TransferSource = 1,
  TransferDestination = 2,
  Sampled = 4,
  Storage = 8,
  ColorAttachment = 16,
  DepthStencilAttachment = 32
};
MOSAIC_ENUM_CLASS_BITWISE_OPERATORS(TextureUsage);

enum class PipelineStage : u64 {
  None = 0,
  Indirect = 1,
  VertexInput = 2,
  VertexShader = 4,
  FragmentShader = 8,
  DepthStencil = 16,
  ColorOutput = 32,
  Compute = 64,
  Transfer = 128,
  Host = 256,
  AllGraphics = 512,
  AllCommands = 1024,
  TessellationControl = 2048,
  TessellationEvaluation = 4096
};
constexpr PipelineStage operator|(PipelineStage a, PipelineStage b) noexcept {
  return PipelineStage(u64(a) | u64(b));
}
constexpr PipelineStage operator&(PipelineStage a, PipelineStage b) noexcept {
  return PipelineStage(u64(a) & u64(b));
}
constexpr PipelineStage &operator|=(PipelineStage &a, PipelineStage b) noexcept {
  return a = a | b;
}
enum class AccessFlags : u64 {
  None = 0,
  IndirectRead = 1,
  IndexRead = 2,
  VertexRead = 4,
  UniformRead = 8,
  ShaderRead = 16,
  ShaderWrite = 32,
  ColorRead = 64,
  ColorWrite = 128,
  DepthStencilRead = 256,
  DepthStencilWrite = 512,
  TransferRead = 1024,
  TransferWrite = 2048,
  HostRead = 4096,
  HostWrite = 8192,
  MemoryRead = 16384,
  MemoryWrite = 32768
};
constexpr AccessFlags operator|(AccessFlags a, AccessFlags b) noexcept {
  return AccessFlags(u64(a) | u64(b));
}
constexpr AccessFlags operator&(AccessFlags a, AccessFlags b) noexcept {
  return AccessFlags(u64(a) & u64(b));
}
constexpr AccessFlags &operator|=(AccessFlags &a, AccessFlags b) noexcept { return a = a | b; }
enum class ImageLayout : u8 {
  Undefined,
  General,
  ShaderReadOnly,
  ColorAttachment,
  DepthStencilAttachment,
  DepthStencilReadOnly,
  TransferSource,
  TransferDestination,
  Present
};
enum class ImageAspect : u8 { Color = 1, Depth = 2, Stencil = 4 };
MOSAIC_ENUM_CLASS_BITWISE_OPERATORS(ImageAspect);

enum class DescriptorTable : u8 {
  SampledImage,
  StorageImage,
  StorageBuffer,
  UniformBuffer,
  Sampler,
  Count
};
enum class ShaderStage : u8 { Vertex, Fragment, Compute, Hull, Domain };
enum class ShaderBinaryFormat : u8 { Spirv, Dxil, MetalAir, NativeBinary };
enum class FrontFace : u8 { CounterClockwise = 0, Clockwise = 1 };
/// Outcome of Acquire and Present. Ready and Suboptimal acquisitions carry an image (present it; a
/// suboptimal swapchain reports OutOfDate on the next Acquire). OutOfDate: call ResizeSwapchain.
/// ZeroExtent: the surface is 0x0 (minimized); skip the frame without resizing and retry later.
/// Timeout: no image this time.
enum class SwapchainStatus : u8 { Ready, Suboptimal, OutOfDate, ZeroExtent, Timeout };

/// "To the end" for buffer sizes and "no limit" for timeouts; Remaining is the same for mip and
/// layer counts.
inline constexpr u64 WholeSize = ~u64{0};
inline constexpr u32 Remaining = ~u32{0};
/// Push constant budget in bytes (32 DWORDs), the same on every backend, leaving root capacity for
/// the bindless descriptor tables.
inline constexpr u32 kPortableMaxPushConstants = 128u;
inline constexpr u32 MaxPushConstants = kPortableMaxPushConstants;

/// Creation parameters of RhiDevice.
struct DeviceDesc {
  window::WindowHandle presentation_window{};
  /// Also check usage flags, ranges, formats and subresources of recorded operations. Handle and
  /// encoder state checks are always made.
  bool validation = false;
  /// Names the per-user directory (platform::fs::UserDataDir) holding the pipeline cache; empty
  /// selects "Mosaic". Read only during RhiDevice::Create.
  std::string_view app_name{};
};
struct DeviceCaps {
  /// Bindless table sizes, indexed by DescriptorTable; index 0 of each is reserved.
  std::array<u32, static_cast<size_t>(DescriptorTable::Count)> descriptor_capacity{};
  u32 push_constant_bytes = MaxPushConstants;
  /// The shader binaries CreateShader takes, and the extension of files that hold them.
  ShaderBinaryFormat shader_format = ShaderBinaryFormat::Spirv;
  std::string_view shader_extension = ".spv";
  bool tile_local_read = false;
  bool tile_local_read_depth_stencil = false;
  bool tile_local_read_multisampled = false;
  bool presentation = false;
  bool shader_int64 = false;
  bool tessellation_shader = false;
  bool sampler_anisotropy = false;
  f32 max_sampler_anisotropy = 1.0f;
  bool depth_clamp = false;
  bool shader_clip_distance = false;
  bool integrated_gpu = false;
  u32 max_tessellation_patch_size = 0u;
  /// MIN / MAX depth resolve (RenderingAttachment::depth_resolve). On formats with a stencil aspect
  /// they additionally require independent_depth_stencil_resolve, because stencil always resolves
  /// sample zero.
  bool depth_resolve_min = false;
  bool depth_resolve_max = false;
  bool independent_depth_stencil_resolve = false;
  /// The device logs driver fault details when it is lost.
  bool device_fault = false;
};
struct MemoryBudget {
  f32 device_used_mb = 0.0f;
  f32 device_budget_mb = 0.0f;
  u64 device_used_bytes = 0;
  u64 device_budget_bytes = 0;
};
/// Size is in bytes; size and usage must be non-zero.
struct BufferDesc {
  u64 size = 0;
  BufferUsage usage = BufferUsage::None;
  MemoryAccess memory = MemoryAccess::Device;
  std::string_view debug_name = {};
};
/// Extents are in texels and samples is a power of two. 3D textures (depth > 1) cannot be
/// attachments or arrays, multisampled textures have one mip, and a cube needs square faces and a
/// multiple of six layers.
struct TextureDesc {
  Format format = Format::UNKNOWN;
  u32 width = 1;
  u32 height = 1;
  u32 depth = 1;
  u32 mip_levels = 1;
  u32 array_layers = 1;
  u32 samples = 1;
  TextureUsage usage = TextureUsage::None;
  bool cube = false;
  std::string_view debug_name = {};
};
/// A subresource of a texture with its own bindless slot(s). The view keeps the texture's memory
/// alive until the GPU is done with the view; destroying the texture destroys its views, after
/// which their handles are invalid. Shaders sample a view in ImageLayout::ShaderReadOnly and store
/// to it in ImageLayout::General; barriers stay on the texture with a SubresourceRange.
struct TextureViewDesc {
  TextureHandle texture{};
  u32 first_mip = 0;
  u32 mip_count = 1; ///< Remaining selects every mip from first_mip.
  u32 first_layer = 0;
  u32 layer_count = 1; ///< More than one makes a 2D array view.
  /// One aspect of the texture; empty selects depth for depth formats, else color.
  ImageAspect aspect{};
  /// Each requires the matching TextureUsage on the texture. A storage view covers exactly one mip
  /// of a single-sampled color texture.
  bool sampled = true;
  bool storage = false;
  /// Sampled cube view of six layers of a cube texture.
  bool cube = false;
  std::string_view debug_name = {};
};
/// bytecode only has to stay valid during RhiDevice::CreateShader.
struct ShaderDesc {
  ShaderStage stage = ShaderStage::Vertex;
  ShaderBinaryFormat format = ShaderBinaryFormat::Spirv;
  std::span<const std::byte> bytecode{};
  std::string_view debug_name = {};
};
struct SpecializationEntry {
  u32 constant_id = 0;
  u32 value = 0;
};
/// The spans and strings are read only during pipeline creation, and the shader modules may be
/// destroyed once it returns. Vertex attribute locations are the indices of the input_layout
/// elements. Viewport, scissor, blend constants and stencil reference are dynamic state set on the
/// encoder.
struct GraphicsPipelineDesc {
  ShaderHandle vertex{};
  ShaderHandle fragment{};
  ShaderHandle hull{};
  ShaderHandle domain{};
  std::string_view vertex_entry = "main";
  std::string_view fragment_entry = "main";
  std::string_view hull_entry = "hullMain";
  std::string_view domain_entry = "domainMain";
  u32 patch_control_points = 0u;
  std::span<const Format> color_formats{};
  Format depth_format = Format::UNKNOWN;
  u32 samples = 1;
  PrimitiveTopology topology = PrimitiveTopology::TRIANGLELIST;
  InputLayout input_layout{};
  RasterizerState rasterizer{};
  FrontFace front_face = FrontFace::CounterClockwise;
  DepthStencilState depth_stencil{};
  BlendState blend{};
  std::span<const SpecializationEntry> vertex_specialization{};
  std::span<const SpecializationEntry> fragment_specialization{};
  /// Stride in bytes by vertex buffer slot. A missing or zero entry takes input_layout.stride, and
  /// failing that the packed size of the slot's elements.
  std::span<const u32> vertex_binding_strides{};
  std::string_view debug_name = {};
};
struct ComputePipelineDesc {
  ShaderHandle shader{};
  std::string_view entry = "main";
  std::span<const SpecializationEntry> specialization{};
  std::string_view debug_name = {};
};
/// What a resource needs from memory; memory_types is a backend bitmask of acceptable types.
struct MemoryRequirements {
  u64 size = 0;
  u64 alignment = 1;
  u32 memory_types = 0;
  MemoryClass allocation_class = MemoryClass::Buffer;
  bool requires_dedicated = false;
  HeapKind heap_kind = HeapKind::GpuOnly;
};
struct TransientHeapDesc {
  u64 size = 0;
  u64 alignment = 1;
  u32 memory_types = 0;
  MemoryClass allocation_class = MemoryClass::Buffer;
  HeapKind heap_kind = HeapKind::GpuOnly;
};
/// Position of a placed resource inside a transient heap; offset in bytes.
struct Placement {
  MemoryHeapHandle heap{};
  u64 offset = 0;
};
/// A submission on one queue's timeline, waited for with RhiDevice::Wait or SubmitDesc::waits.
/// Points are only meaningful on the device that returned them.
struct TimelinePoint {
  u64 value = 0;
  u16 device = 0;
  QueueType queue = QueueType::Graphics;
  bool operator==(const TimelinePoint &) const = default;
};
struct TimelineWait {
  TimelinePoint point{};
  PipelineStage stage = PipelineStage::AllCommands;
};
/// How the window system uses the alpha of a swapchain's images.
enum class CompositeAlpha : u8 {
  Opaque,         ///< Alpha is ignored.
  PreMultiplied,  ///< Color is already multiplied by alpha.
  PostMultiplied, ///< The window system multiplies color by alpha.
  Inherit,        ///< Decided by the window; the driver does not say how.
};
struct SwapchainDesc {
  u32 width = 0;
  u32 height = 0;
  bool vsync = true;
  /// The mode to use if the surface offers it. A mode that keeps alpha falls back to Inherit and
  /// then to Opaque; RhiDevice::GetSwapchainCompositeAlpha tells which one was chosen.
  CompositeAlpha composite_alpha = CompositeAlpha::Opaque;
  /// The window to present to; empty means DeviceDesc::presentation_window. A window has at most
  /// one swapchain, which must be destroyed before the window is closed.
  window::WindowHandle window{};
};
/// One acquired swapchain image. image is borrowed: it cannot be destroyed or viewed, and it
/// becomes invalid once the image is presented or released. It is null when status carries no
/// image.
struct Acquisition {
  SwapchainHandle swapchain{};
  TextureHandle image{};
  u64 serial = 0;
  u32 width = 0;
  u32 height = 0;
  Format format = Format::UNKNOWN;
  SwapchainStatus status = SwapchainStatus::Ready;
};
/// waits are points the submission waits for on the GPU. acquisition must be set for the submission
/// that renders to a swapchain image: it has to be on the graphics queue and reference the image.
struct SubmitDesc {
  std::span<const TimelineWait> waits{};
  const Acquisition *acquisition = nullptr;
};

struct BarrierScope {
  PipelineStage stage = PipelineStage::None;
  AccessFlags access = AccessFlags::None;
};
struct MemoryBarrier {
  BarrierScope before{};
  BarrierScope after{};
};
struct BufferBarrier {
  BufferHandle buffer{};
  BarrierScope before{};
  BarrierScope after{};
  u64 offset = 0;
  u64 size = WholeSize;
};
struct SubresourceRange {
  ImageAspect aspects = ImageAspect::Color;
  u32 first_mip = 0;
  u32 mip_count = Remaining;
  u32 first_layer = 0;
  u32 layer_count = Remaining;
};
/// A layout transition and dependency on part of a texture. new_layout must not be Undefined;
/// old_layout = Undefined discards the contents.
struct TextureBarrier {
  TextureHandle texture{};
  BarrierScope before{};
  BarrierScope after{};
  ImageLayout old_layout = ImageLayout::Undefined;
  ImageLayout new_layout = ImageLayout::General;
  SubresourceRange range{};
  /// Optional queue family ownership transfer. Both must be set, identically, on the release
  /// barrier (recorded on src_queue) and the acquire barrier (on dst_queue); leaving either unset
  /// transfers nothing.
  std::optional<QueueType> src_queue{};
  std::optional<QueueType> dst_queue{};
};
struct Barriers {
  std::span<const MemoryBarrier> memory{};
  std::span<const BufferBarrier> buffers{};
  std::span<const TextureBarrier> textures{};
};
enum class BlitFilter : u8 { Nearest, Linear };
/// How a multisampled depth attachment collapses into its resolve target.
enum class DepthResolveMode : u8 { SampleZero, Min, Max };
/// One attachment of a rendering scope. texture must already be in layout; record the barrier
/// first.
struct RenderingAttachment {
  TextureHandle texture{};
  ImageLayout layout = ImageLayout::ColorAttachment;
  LoadOp load = LoadOp::LOAD;
  StoreOp store = StoreOp::STORE;
  std::array<f32, 4> clear_color{};
  f32 clear_depth = 0.0f; ///< Reverse-Z far plane (matches kDepthClearFar).
  u32 clear_stencil = 0;
  u32 mip = 0;
  u32 layer = 0;
  TextureHandle resolve_texture{};
  ImageLayout resolve_layout = ImageLayout::ColorAttachment;
  u32 resolve_mip = 0;
  u32 resolve_layer = 0;
  /// Stencil aspect operations of a depth/stencil attachment; unset follows load and store. Invalid
  /// on formats without stencil.
  std::optional<LoadOp> stencil_load{};
  std::optional<StoreOp> stencil_store{};
  /// Depth attachments with a resolve_texture only; see DeviceCaps.
  DepthResolveMode depth_resolve = DepthResolveMode::SampleZero;
};
/// Render area in texels and layer count, with at most 8 color attachments. The pointed-to
/// attachments are only read by BeginRendering.
struct RenderingDesc {
  u32 width = 0;
  u32 height = 0;
  u32 layers = 1;
  std::span<const RenderingAttachment> colors{};
  const RenderingAttachment *depth_stencil = nullptr;
};
/// Offsets and size in bytes.
struct BufferCopy {
  u64 source_offset = 0;
  u64 destination_offset = 0;
  u64 size = 0;
};
/// A box of texels in one mip and layer.
struct TextureRegion {
  ImageAspect aspect = ImageAspect::Color;
  u32 mip = 0;
  u32 layer = 0;
  u32 x = 0, y = 0, z = 0;
  u32 width = 1, height = 1, depth = 1;
};
struct BufferTextureCopy {
  u64 buffer_offset = 0;
  TextureRegion texture{};
  /// Byte strides of the buffer data. Zero selects tight packing.
  u64 row_pitch = 0, slice_pitch = 0;
};

namespace detail {
struct DeviceState;
struct EncoderState;
} // namespace detail

class RhiDevice;

/// Records one command buffer for one queue, obtained from RhiDevice::BeginCommands and consumed by
/// Submit; destroying it unsubmitted discards the work. One thread at a time may use an encoder,
/// while different encoders may record concurrently. It must not outlive its device.
/// Resources named by a command are kept alive until the GPU is done with them, even if destroyed
/// meanwhile. A failed call records nothing: InvalidArgument for a bad handle, argument or state
/// (and, with validation, bad usage or range), DeviceLost once the device is lost.
class MOSAIC_RHI_API CommandEncoder {
public:
  CommandEncoder(CommandEncoder &&) noexcept;
  CommandEncoder &operator=(CommandEncoder &&) noexcept;
  ~CommandEncoder();

  /// Graphics queue only, not nested. Sets no viewport or scissor; set them before drawing.
  [[nodiscard]] VoidResult BeginRendering(const RenderingDesc &);
  [[nodiscard]] VoidResult EndRendering();
  /// Only outside a rendering scope.
  [[nodiscard]] VoidResult Barrier(const Barriers &);
  [[nodiscard]] VoidResult Barrier(const MemoryBarrier &barrier) {
    return Barrier(Barriers{.memory = std::span<const MemoryBarrier>{&barrier, 1}});
  }
  [[nodiscard]] VoidResult Barrier(const BufferBarrier &barrier) {
    return Barrier(Barriers{.buffers = std::span<const BufferBarrier>{&barrier, 1}});
  }
  [[nodiscard]] VoidResult Barrier(const TextureBarrier &barrier) {
    return Barrier(Barriers{.textures = std::span<const TextureBarrier>{&barrier, 1}});
  }
  /// Compute pipelines cannot be bound inside rendering, graphics pipelines only on a graphics
  /// encoder.
  [[nodiscard]] VoidResult BindPipeline(PipelineHandle);
  /// offset and size are in bytes, multiples of 4 within MaxPushConstants, and a pipeline must be
  /// bound.
  [[nodiscard]] VoidResult PushConstants(u32 offset, std::span<const std::byte>);
  template <typename T>
    requires(!std::is_convertible_v<const T &, std::span<const std::byte>>)
  [[nodiscard]] VoidResult PushConstants(u32 offset, const T &value) {
    static_assert(std::is_trivially_copyable_v<T>,
                  "PushConstants<T> requires a trivially copyable type");
    return PushConstants(
        offset, std::span<const std::byte>{std::as_bytes(std::span<const T, 1>{&value, 1})});
  }
  [[nodiscard]] VoidResult BindVertexBuffer(u32 slot, BufferHandle, u64 offset = 0);
  [[nodiscard]] VoidResult BindIndexBuffer(BufferHandle, IndexFormat, u64 offset = 0);
  [[nodiscard]] VoidResult SetViewport(const Viewport &);
  /// Scissor::right and bottom are exclusive edges, not a width and height.
  [[nodiscard]] VoidResult SetScissor(const Scissor &);
  [[nodiscard]] VoidResult SetStencilReference(u32 ref);
  [[nodiscard]] VoidResult SetBlendConstants(const f32 rgba[4]);
  [[nodiscard]] VoidResult Draw(u32 vertices, u32 instances = 1, u32 first_vertex = 0,
                                u32 first_instance = 0);
  [[nodiscard]] VoidResult DrawIndexed(u32 indices, u32 instances = 1, u32 first_index = 0,
                                       i32 vertex_offset = 0, u32 first_instance = 0);
  /// The buffer holds count records of {u32 index_count, u32 instance_count, u32 first_index, i32
  /// vertex_offset, u32 first_instance}, stride bytes apart (at least 20, a multiple of 4).
  [[nodiscard]] VoidResult DrawIndexedIndirect(BufferHandle, u64 offset, u32 count, u32 stride);
  /// As DrawIndexedIndirect, with the draw count read from a u32 in count_buffer and capped at
  /// max_count.
  [[nodiscard]] VoidResult DrawIndexedIndirectCount(BufferHandle, u64 offset,
                                                    BufferHandle count_buffer, u64 count_offset,
                                                    u32 max_count, u32 stride);
  [[nodiscard]] VoidResult Dispatch(u32 x, u32 y, u32 z);
  /// args holds three u32 group counts at offset, a multiple of 4.
  [[nodiscard]] VoidResult DispatchIndirect(BufferHandle args, u64 offset = 0);
  /// Outside rendering. Copies within one buffer must not overlap.
  [[nodiscard]] VoidResult CopyBuffer(BufferHandle source, BufferHandle destination,
                                      const BufferCopy &);
  /// Outside rendering, between distinct textures with equal region extents. Layouts are
  /// TransferSource / TransferDestination or General.
  [[nodiscard]] VoidResult CopyTexture(TextureHandle source, ImageLayout source_layout,
                                       TextureHandle destination, ImageLayout destination_layout,
                                       const TextureRegion &source_region,
                                       const TextureRegion &destination_region);
  /// Scaled copy between single-sampled, uncompressed textures on the graphics queue, outside
  /// rendering. Linear filtering needs filterable color formats.
  [[nodiscard]] VoidResult BlitTexture(TextureHandle source, ImageLayout source_layout,
                                       TextureHandle destination, ImageLayout destination_layout,
                                       const TextureRegion &source_region,
                                       const TextureRegion &destination_region,
                                       BlitFilter filter = BlitFilter::Linear);
  /// Writes value into every u32 of the range outside rendering. The buffer needs
  /// TransferDestination usage; offset and size are multiples of 4, and WholeSize fills from offset
  /// up to the last whole u32. Synchronize as a PipelineStage::Transfer /
  /// AccessFlags::TransferWrite operation.
  [[nodiscard]] VoidResult FillBuffer(BufferHandle, u64 offset, u64 size, u32 value);
  [[nodiscard]] VoidResult CopyBufferToTexture(BufferHandle, TextureHandle, ImageLayout,
                                               const BufferTextureCopy &);
  [[nodiscard]] VoidResult CopyTextureToBuffer(TextureHandle, ImageLayout, BufferHandle,
                                               const BufferTextureCopy &);
  [[nodiscard]] VoidResult BeginDebugLabel(std::string_view name,
                                           std::array<f32, 4> color = {0.2f, 0.6f, 1.0f, 1.0f});
  [[nodiscard]] VoidResult EndDebugLabel();
  /// Starts a named GPU timing, reported by RhiDevice::GetLastGpuTimings. Timings do not nest: a
  /// begin while one is open, past kMaxGpuPassTimings, off the graphics queue or without device
  /// support records nothing. Labels are truncated to 47 characters.
  [[nodiscard]] VoidResult BeginTimestamp(std::string_view label);
  [[nodiscard]] VoidResult EndTimestamp();
  /// Declares that this submission accesses a resource the encoder otherwise does not see,
  /// typically one reached only through a bindless index or device address. Needed for
  /// WaitForBufferReuse to account for the access.
  [[nodiscard]] VoidResult UseResource(BufferHandle);
  [[nodiscard]] VoidResult UseResource(TextureHandle);
  [[nodiscard]] VoidResult UseResource(SamplerHandle);
  [[nodiscard]] VoidResult UseResource(TextureViewHandle);

private:
  friend class RhiDevice;
  explicit CommandEncoder(std::unique_ptr<detail::EncoderState>);
  std::unique_ptr<detail::EncoderState> state_;
};

/// The graphics device. Resource creation, destruction, queries and submission are thread safe. It
/// must outlive its encoders and every object holding its handles.
/// After a device loss calls fail with ErrorCategory::DeviceLost; create a new device to recover.
/// Destroy still retires handles.
class MOSAIC_RHI_API RhiDevice {
public:
  /// An empty DeviceDesc::presentation_window gives a headless device without swapchain support.
  [[nodiscard]] static Result<std::unique_ptr<RhiDevice>> Create(const DeviceDesc & = {});
  ~RhiDevice();
  [[nodiscard]] DeviceCaps GetCaps() const noexcept;
  [[nodiscard]] MemoryBudget QueryMemoryBudget() const;
  /// True when both classes run on one hardware queue and share its timeline.
  [[nodiscard]] bool SameQueue(QueueType, QueueType) const noexcept;

  [[nodiscard]] Result<BufferHandle> CreateBuffer(const BufferDesc &);
  [[nodiscard]] Result<TextureHandle> CreateTexture(const TextureDesc &);
  [[nodiscard]] Result<SamplerHandle> CreateSampler(const SamplerDesc &);
  /// Fails for swapchain images.
  [[nodiscard]] Result<TextureViewHandle> CreateTextureView(const TextureViewDesc &);
  /// Create plus GetBindlessIndex. On failure, including usage that has no slot in the requested
  /// table, nothing is left allocated.
  [[nodiscard]] Result<BoundBuffer> CreateBoundBuffer(const BufferDesc &, DescriptorTable);
  [[nodiscard]] Result<BoundTexture> CreateBoundTexture(const TextureDesc &, bool sampled = true,
                                                        bool storage = false);
  [[nodiscard]] Result<BoundSampler> CreateBoundSampler(const SamplerDesc &);
  [[nodiscard]] Result<ShaderHandle> CreateShader(const ShaderDesc &);
  [[nodiscard]] Result<PipelineHandle> CreateGraphicsPipeline(const GraphicsPipelineDesc &);
  [[nodiscard]] Result<PipelineHandle> CreateComputePipeline(const ComputePipelineDesc &);
  [[nodiscard]] Result<MemoryRequirements> GetBufferMemoryRequirements(const BufferDesc &);
  [[nodiscard]] Result<MemoryRequirements> GetTextureMemoryRequirements(const TextureDesc &);
  /// Device-local memory (HeapKind::GpuOnly or RenderTargetTransient) that placed resources alias.
  /// A placement needs the heap's allocation_class and heap_kind, a memory type among its
  /// MemoryRequirements, and an offset and heap alignment that are multiples of its alignment.
  /// Destroying the heap is safe while placed resources live: the memory is released after the last
  /// of them.
  /// The RHI inserts no aliasing barriers. Before first using a resource whose memory another
  /// resource used, record a MemoryBarrier from the previous user's stages and writes to the new
  /// user's, and transition a texture from ImageLayout::Undefined; its contents are undefined.
  [[nodiscard]] Result<MemoryHeapHandle> CreateTransientHeap(const TransientHeapDesc &);
  [[nodiscard]] Result<BufferHandle> CreatePlacedBuffer(const BufferDesc &, Placement);
  [[nodiscard]] Result<TextureHandle> CreatePlacedTexture(const TextureDesc &, Placement);
  /// Destroy invalidates the handle at once and releases the object and its bindless slot only
  /// after the GPU work that may use it has finished, at a later CollectGarbage, Acquire or
  /// allocation. Fails for swapchain images and for a swapchain with an acquired image; destroying
  /// a swapchain waits for its presentation work.
  [[nodiscard]] VoidResult Destroy(BufferHandle);
  [[nodiscard]] VoidResult Destroy(TextureHandle);
  [[nodiscard]] VoidResult Destroy(SamplerHandle);
  [[nodiscard]] VoidResult Destroy(ShaderHandle);
  [[nodiscard]] VoidResult Destroy(PipelineHandle);
  [[nodiscard]] VoidResult Destroy(MemoryHeapHandle);
  [[nodiscard]] VoidResult Destroy(SwapchainHandle);
  [[nodiscard]] VoidResult Destroy(TextureViewHandle);

  /// Index of the resource in the given bindless table; InvalidArgument when its usage gave it none
  /// there.
  [[nodiscard]] Result<u32> GetBindlessIndex(BufferHandle, DescriptorTable) const;
  [[nodiscard]] Result<ImageAspect> GetTextureAspects(TextureHandle) const;
  [[nodiscard]] Result<u32> GetBindlessIndex(TextureHandle, DescriptorTable) const;
  [[nodiscard]] Result<u32> GetBindlessIndex(SamplerHandle,
                                             DescriptorTable = DescriptorTable::Sampler) const;
  [[nodiscard]] Result<u32> GetBindlessIndex(TextureViewHandle, DescriptorTable) const;
  /// Needs BufferUsage::DeviceAddress.
  [[nodiscard]] Result<u64> GetBufferDeviceAddress(BufferHandle) const;
  /// Blocks until the submissions that referenced the buffer have finished, so it can be rewritten;
  /// fails while an unsubmitted encoder references it. Only references the encoders saw count (see
  /// CommandEncoder::UseResource). The caller then owns the buffer exclusively until it is next
  /// submitted.
  [[nodiscard]] VoidResult WaitForBufferReuse(BufferHandle);
  /// Non-blocking snapshot of the highest queue timeline values known to use the buffer.
  /// If an open encoder currently pins the buffer, canonical queue entries are WholeSize;
  /// re-query after the encoder is submitted or dropped to obtain concrete fence values.
  [[nodiscard]] Result<std::array<u64, 3>> GetBufferLastUse(BufferHandle) const;
  /// The persistent mapping of an Upload or Readback buffer, valid until it is destroyed; placed
  /// and Device buffers cannot be mapped. Does not synchronize with the GPU.
  [[nodiscard]] Result<std::span<std::byte>> MapBuffer(BufferHandle);
  /// Flush after CPU writes, before submitting work that reads them; invalidate after the GPU has
  /// finished, before reading its writes. offset and size in bytes.
  [[nodiscard]] VoidResult FlushMappedBuffer(BufferHandle, u64 offset = 0, u64 size = WholeSize);
  [[nodiscard]] VoidResult InvalidateMappedBuffer(BufferHandle, u64 offset = 0,
                                                  u64 size = WholeSize);

  [[nodiscard]] Result<CommandEncoder> BeginCommands(QueueType);
  /// Consumes the encoder, also when it fails. The span form submits a non-empty batch for one
  /// queue, in order, under one timeline point.
  [[nodiscard]] Result<TimelinePoint> Submit(CommandEncoder &&, const SubmitDesc & = {});
  [[nodiscard]] Result<TimelinePoint> Submit(std::span<CommandEncoder> encoders,
                                             const SubmitDesc & = {});
  /// Empty submission: a point after everything submitted to the queue so far.
  [[nodiscard]] Result<TimelinePoint> Signal(QueueType);
  /// Highest completed TimelinePoint::value of the queue.
  [[nodiscard]] Result<u64> QueryTimeline(QueueType);
  /// Blocks the CPU until point completes; false on timeout (nanoseconds). A timeout of 0 polls.
  [[nodiscard]] Result<bool> Wait(TimelinePoint, u64 timeout_ns = WholeSize);
  /// Releases destroyed resources and finished command buffers the GPU no longer uses. Call it
  /// periodically when not acquiring swapchain images.
  [[nodiscard]] VoidResult CollectGarbage();
  /// Writes the pipeline cache to disk now.
  [[nodiscard]] VoidResult FlushPipelineCache();
  /// Timestamps of the newest completed command buffer they were collected from, so they lag by a
  /// frame or more; empty without any.
  [[nodiscard]] std::vector<GpuPassTiming> GetLastGpuTimings() const;

  /// Needs a device created with a presentation window, also to present to another one. Extent in
  /// pixels, both non-zero. Call it on the main thread, like all window functions.
  [[nodiscard]] Result<SwapchainHandle> CreateSwapchain(const SwapchainDesc &);
  [[nodiscard]] Result<Format> GetSwapchainFormat(SwapchainHandle) const;
  /// The mode in use, which can differ from the one asked for.
  [[nodiscard]] Result<CompositeAlpha> GetSwapchainCompositeAlpha(SwapchainHandle) const;
  /// Recreates the images; the format may change. Fails while an image is acquired or an open
  /// encoder holds one, and for a window other than the swapchain's own.
  [[nodiscard]] VoidResult ResizeSwapchain(SwapchainHandle, const SwapchainDesc &);
  /// At most one image of a swapchain can be acquired at a time. The wait for the presentation
  /// engine is capped at one second, so SwapchainStatus::Timeout is possible even with WholeSize.
  /// Finish every successful acquisition that carries an image with Present or
  /// ReleaseAcquiredImage.
  [[nodiscard]] Result<Acquisition> Acquire(SwapchainHandle, u64 timeout_ns = WholeSize);
  /// Requires a successful Submit with SubmitDesc::acquisition set to this acquisition.
  [[nodiscard]] Result<SwapchainStatus> Present(const Acquisition &);
  /// Gives the image back without presenting it.
  [[nodiscard]] VoidResult ReleaseAcquiredImage(const Acquisition &);

private:
  explicit RhiDevice(std::unique_ptr<detail::DeviceState>);
  std::unique_ptr<detail::DeviceState> state_;
};
/// Move-only RAII guard for CommandEncoder::BeginRendering / EndRendering. The destructor discards
/// the EndRendering error; call End() to see it. The encoder must outlive the guard.
class RenderScope {
public:
  RenderScope() noexcept = default;
  RenderScope(const RenderScope &) = delete;
  RenderScope &operator=(const RenderScope &) = delete;
  RenderScope(RenderScope &&other) noexcept : encoder_(std::exchange(other.encoder_, nullptr)) {}
  RenderScope &operator=(RenderScope &&other) noexcept {
    if (this != &other) {
      if (encoder_)
        (void)encoder_->EndRendering();
      encoder_ = std::exchange(other.encoder_, nullptr);
    }
    return *this;
  }
  ~RenderScope() {
    if (encoder_)
      (void)encoder_->EndRendering();
  }

  [[nodiscard]] static Result<RenderScope> Begin(CommandEncoder &encoder,
                                                 const RenderingDesc &desc) {
    if (auto result = encoder.BeginRendering(desc); !result)
      return std::unexpected(result.error());
    return RenderScope(&encoder);
  }

  [[nodiscard]] VoidResult End() {
    if (!encoder_)
      return {};
    CommandEncoder *enc = std::exchange(encoder_, nullptr);
    return enc->EndRendering();
  }

  [[nodiscard]] explicit operator bool() const noexcept { return encoder_ != nullptr; }

private:
  explicit RenderScope(CommandEncoder *encoder) noexcept : encoder_(encoder) {}
  CommandEncoder *encoder_ = nullptr;
};

/// Move-only RAII guard for an acquired swapchain image. Releases it on destruction unless
/// Present() or Release() already did. The device must outlive the guard.
class AcquiredImage {
public:
  AcquiredImage() noexcept = default;
  AcquiredImage(RhiDevice &device, const Acquisition &acquisition) noexcept
      : device_(&device), acquisition_(acquisition), active_(static_cast<bool>(acquisition.image)) {
  }
  AcquiredImage(const AcquiredImage &) = delete;
  AcquiredImage &operator=(const AcquiredImage &) = delete;
  AcquiredImage(AcquiredImage &&other) noexcept
      : device_(std::exchange(other.device_, nullptr)), acquisition_(other.acquisition_),
        active_(std::exchange(other.active_, false)) {}
  AcquiredImage &operator=(AcquiredImage &&other) noexcept {
    if (this != &other) {
      if (device_ && active_)
        (void)device_->ReleaseAcquiredImage(acquisition_);
      device_ = std::exchange(other.device_, nullptr);
      acquisition_ = other.acquisition_;
      active_ = std::exchange(other.active_, false);
    }
    return *this;
  }
  ~AcquiredImage() {
    if (device_ && active_)
      (void)device_->ReleaseAcquiredImage(acquisition_);
  }

  [[nodiscard]] static Result<AcquiredImage> Acquire(RhiDevice &device, SwapchainHandle swapchain,
                                                     u64 timeout_ns = WholeSize) {
    auto acquired = device.Acquire(swapchain, timeout_ns);
    if (!acquired)
      return std::unexpected(acquired.error());
    return AcquiredImage(device, *acquired);
  }

  [[nodiscard]] Result<SwapchainStatus> Present() {
    if (!device_ || !active_)
      return std::unexpected(
          Error{ErrorCategory::InvalidArgument, "No active acquired swapchain image"});
    auto result = device_->Present(acquisition_);
    if (result)
      active_ = false;
    return result;
  }

  [[nodiscard]] VoidResult Release() {
    if (!device_ || !active_)
      return {};
    active_ = false;
    return device_->ReleaseAcquiredImage(acquisition_);
  }

  [[nodiscard]] const Acquisition &Get() const noexcept { return acquisition_; }
  [[nodiscard]] const Acquisition *operator->() const noexcept { return &acquisition_; }
  [[nodiscard]] TextureHandle Image() const noexcept { return acquisition_.image; }
  [[nodiscard]] SwapchainStatus Status() const noexcept { return acquisition_.status; }
  /// True while an image is held; false when the acquire status carried none.
  [[nodiscard]] explicit operator bool() const noexcept {
    return active_ && static_cast<bool>(acquisition_.image);
  }

private:
  RhiDevice *device_ = nullptr;
  Acquisition acquisition_{};
  bool active_ = false;
};

} // namespace mosaic::rhi
