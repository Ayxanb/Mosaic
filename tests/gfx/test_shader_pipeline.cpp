#include <doctest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

#include <mosaic/assets/assets.hpp>
#include <mosaic/gfx/pass.hpp>
#include <mosaic/gfx_3d/gpu_cull_pass.hpp>
#include <mosaic/gfx_3d/render_passes.hpp>
#include <mosaic/gfx/shader_hot_reload.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>
#include <mosaic/gfx/shader_pipeline.hpp>
#include <mosaic/platform/process.hpp>
#include <mosaic/rhi/rhi_device.hpp>

#include "test_stub_shaders.hpp"

namespace {

using namespace mosaic;
using namespace mosaic::gfx;

struct ScopedTempDir {
  std::filesystem::path path;

  ScopedTempDir() {
    static std::atomic<u64> counter{0u};
    const u64 id = counter.fetch_add(1u, std::memory_order_relaxed);
    std::error_code ec;
    path = std::filesystem::temp_directory_path(ec) / ("mosaic_sp_test_" + std::to_string(id));
    std::filesystem::remove_all(path, ec);
    std::filesystem::create_directories(path, ec);
  }

  ~ScopedTempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

void WriteBytes(const std::filesystem::path &p, const void *data, size_t size) {
  std::error_code ec;
  std::filesystem::create_directories(p.parent_path(), ec);
  std::ofstream out(p, std::ios::binary | std::ios::trunc);
  REQUIRE(out.is_open());
  out.write(static_cast<const char *>(data), static_cast<std::streamsize>(size));
  REQUIRE(out.good());
}

void WritePackManifest(const std::filesystem::path &pack_root) {
  const std::string manifest =
      "{\n  \"id\": \"test_pack\",\n  \"version\": \"1.0.0\",\n  \"host_api\": \"" +
      ToString(HostApiRange()) + "\",\n  \"load_order\": 1\n}\n";
  WriteBytes(pack_root / "pack.json", manifest.data(), manifest.size());
}

/* False when this build cooks no shaders. Shaders that were cooked but are not found are a failure.
 */
[[nodiscard]] bool MountCookedShaders(Assets &assets) {
#if defined(MOSAIC_TEST_HAS_SHADERS) && MOSAIC_TEST_HAS_SHADERS
  REQUIRE(assets.MountEngineDefaults(platform::GetExecutablePath()).has_value());
  REQUIRE(assets.ReadBytes("assets/shaders/tonemap_post.fragment.spv").has_value());
  return true;
#else
  (void)assets;
  MESSAGE("Skipping: this build cooks no engine shaders");
  return false;
#endif
}

/* Name to byte offset of each member of a storage buffer struct in a SPIR-V module. */
[[nodiscard]] std::map<std::string, std::size_t> SpirvStructOffsets(std::span<const u32> words,
                                                                    std::string_view struct_name) {
  constexpr u32 kOpName = 5u;
  constexpr u32 kOpMemberName = 6u;
  constexpr u32 kOpMemberDecorate = 72u;
  constexpr u32 kDecorationOffset = 35u;
  std::vector<u32> ids;
  std::map<std::pair<u32, u32>, std::string> names;
  std::map<std::pair<u32, u32>, u32> offsets;
  for (size_t i = 5u; i < words.size();) {
    const u32 count = words[i] >> 16u;
    if (count == 0u || i + count > words.size())
      break;
    const auto text = [&](size_t first) {
      return std::string(reinterpret_cast<const char *>(&words[i + first]));
    };
    switch (words[i] & 0xFFFFu) {
    case kOpName:
      if (text(2u).starts_with(struct_name))
        ids.push_back(words[i + 1u]);
      break;
    case kOpMemberName:
      names[{words[i + 1u], words[i + 2u]}] = text(3u);
      break;
    case kOpMemberDecorate:
      if (words[i + 3u] == kDecorationOffset)
        offsets[{words[i + 1u], words[i + 2u]}] = words[i + 4u];
      break;
    default:
      break;
    }
    i += count;
  }
  std::map<std::string, std::size_t> result;
  for (const auto &[member, offset] : offsets)
    if (std::ranges::contains(ids, member.first))
      result[names[member]] = offset;
  return result;
}

} /* namespace */

TEST_SUITE("ShaderPipeline") {

  TEST_CASE("Descriptor defaults and ShaderPipeline move semantics") {
    static_assert(!std::is_copy_constructible_v<ShaderPipeline>);
    static_assert(!std::is_copy_assignable_v<ShaderPipeline>);
    static_assert(std::is_nothrow_move_constructible_v<ShaderPipeline>);
    static_assert(std::is_nothrow_move_assignable_v<ShaderPipeline>);

    const MaterialPipelineDesc mat{};
    CHECK(mat.vertex_entry == "vertexMain");
    CHECK(mat.fragment_entry == "fragmentMain");
    CHECK(mat.color_formats.size() == 1u);
    CHECK(mat.color_formats[0] == rhi::Format::R16G16B16A16_FLOAT);
    CHECK(mat.depth_format == rhi::Format::D32_FLOAT);
    CHECK(mat.samples == 1u);
    CHECK(mat.blend_mode == MaterialBlendMode::Opaque);
    CHECK(mat.cull_mode == rhi::CullMode::BACK);
    CHECK(mat.depth_test == true);
    CHECK(mat.depth_write == true);
    CHECK(mat.depth_func == rhi::ComparisonFunc::GREATER_EQUAL);

    const FullscreenPipelineDesc fs{};
    CHECK(fs.vertex_entry == "vertexMain");
    CHECK(fs.fragment_entry == "fragmentMain");
    CHECK(fs.color_format == rhi::Format::R16G16B16A16_FLOAT);
    CHECK(fs.samples == 1u);
    CHECK(fs.blend_mode == FullscreenBlendMode::Replace);

    const ComputePipelineDesc cs{};
    CHECK(cs.entry == "computeMain");

    ShaderPipeline a;
    CHECK_FALSE(a.IsValid());
    CHECK_FALSE(static_cast<bool>(a));
    CHECK_FALSE(a.IsCompute());

    ShaderPipeline b(std::move(a));
    CHECK_FALSE(b.IsValid());

    auto dev_res = rhi::RhiDevice::Create({});
    if (dev_res) {
      b.Destroy(**dev_res);
    }
  }

  TEST_CASE("ShaderPipeline rejects missing, empty, unaligned, and corrupt SPIR-V") {
    auto dev_res = rhi::RhiDevice::Create({});
    if (!dev_res) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
      REQUIRE_MESSAGE(dev_res.has_value(),
                      "Null RHI RhiDevice::Create failed: ", dev_res.error().message);
#else
      MESSAGE("Skipping: no RHI device: ", dev_res.error().message);
      return;
#endif
    }
    auto &dev = **dev_res;

    ScopedTempDir tmp;
    WritePackManifest(tmp.path);

    const std::array<u8, 3> unaligned = {1u, 2u, 3u};
    WriteBytes(tmp.path / "assets" / "unaligned.spv", unaligned.data(), unaligned.size());

    const std::array<u32, 5> bad_magic = {0xDEADBEEFu, 0x00010500u, 0u, 1u, 0u};
    WriteBytes(tmp.path / "assets" / "bad_magic.spv", bad_magic.data(), sizeof(bad_magic));

    Assets assets;
    REQUIRE(assets.MountPack(tmp.path.string()).has_value());

    CHECK_FALSE(
        ShaderPipeline::CreateMaterial(dev, assets, {.vertex_shader = "", .fragment_shader = "x"})
            .has_value());
    CHECK_FALSE(ShaderPipeline::CreateMaterial(
                    dev, assets, {.vertex_shader = "assets/missing", .fragment_shader = "x"})
                    .has_value());
    CHECK_FALSE(ShaderPipeline::CreateFullscreen(
                    dev, assets,
                    {.vertex_shader = "assets/unaligned", .fragment_shader = "assets/bad_magic"})
                    .has_value());
    CHECK_FALSE(ShaderPipeline::CreateFullscreen(
                    dev, assets,
                    {.vertex_shader = "assets/bad_magic", .fragment_shader = "assets/bad_magic"})
                    .has_value());
    CHECK_FALSE(ShaderPipeline::CreateCompute(dev, assets, {.compute_shader = "assets/bad_magic"})
                    .has_value());
    CHECK_FALSE(
        ShaderPipeline::CreateMaterial(
            dev, assets, {.vertex_shader = "x", .fragment_shader = "y", .color_formats = {}})
            .has_value());
  }

  TEST_CASE("Pipeline creation fails when C++ struct sizes contradict the shader sidecars") {
    auto dev_res = rhi::RhiDevice::Create({});
    if (!dev_res) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
      REQUIRE_MESSAGE(dev_res.has_value(),
                      "Null RHI RhiDevice::Create failed: ", dev_res.error().message);
#else
      MESSAGE("Skipping: no RHI device: ", dev_res.error().message);
      return;
#endif
    }
    auto &dev = **dev_res;

    ScopedTempDir tmp;
    WritePackManifest(tmp.path);
    const std::array<u32, 5> module = {0x07230203u, 0x00010600u, 0u, 1u, 0u};
    const std::string sidecar =
        R"({"push_constants":[{"size":112,"type_name":"Push"}],)"
        R"("bindings":[{"storage_class":"Uniform","type_name":"Frame","size":304},)"
        R"({"storage_class":"StorageBuffer","type_name":"ObjectData","size":192}]})";
    WriteBytes(tmp.path / "assets" / "a.spv", module.data(), sizeof(module));
    WriteBytes(tmp.path / "assets" / "a.spv.json", sidecar.data(), sidecar.size());
    WriteBytes(tmp.path / "assets" / "bare.spv", module.data(), sizeof(module));

    Assets assets;
    REQUIRE(assets.MountPack(tmp.path.string()).has_value());

    const std::array<std::string_view, 1> paths = {"assets/a"};
    const auto check = [&](const ShaderBlockSizes &sizes) {
      return ValidateShaderBlockSizes({}, assets, paths, sizes).has_value();
    };
    CHECK(check({}));
    CHECK(
        check({.push_constants = 112u, .uniform_blocks = {{"Frame", 304u}, {"ObjectData", 192u}}}));
    CHECK_FALSE(check({.push_constants = 96u}));
    CHECK_FALSE(check({.push_constants = 128u}));
    CHECK_FALSE(check({.uniform_blocks = {{"Frame", 288u}}}));
    CHECK_FALSE(check({.uniform_blocks = {{"ObjectData", 128u}}}));
    CHECK_FALSE(check({.uniform_blocks = {{"Missing", 16u}}}));

    const std::array<std::string_view, 1> bare = {"assets/bare"};
    CHECK(ValidateShaderBlockSizes({}, assets, bare, {}).has_value());
    CHECK_FALSE(ValidateShaderBlockSizes({}, assets, bare, {.push_constants = 112u}).has_value());

    const auto loads = [&](std::string_view path, u32 push_bytes) {
      return LoadShaderModule(dev, assets, path, rhi::ShaderStage::Compute, push_bytes).has_value();
    };
    CHECK(loads("assets/a", 0u));
    CHECK(loads("assets/a", 112u));
    CHECK_FALSE(loads("assets/a", 64u));
    CHECK(loads("assets/bare", 64u)); /* no sidecar, nothing to compare */

    const auto mismatch = ShaderPipeline::CreateCompute(
        dev, assets, {.compute_shader = "assets/a", .block_sizes = {.push_constants = 64u}});
    REQUIRE_FALSE(mismatch.has_value());
    CHECK(mismatch.error().category == ErrorCategory::InvalidArgument);
    CHECK_FALSE(ShaderPipeline::CreateMaterial(dev, assets,
                                               {.vertex_shader = "assets/a",
                                                .fragment_shader = "assets/a",
                                                .block_sizes = {.push_constants = 64u}})
                    .has_value());
    CHECK_FALSE(ShaderPipeline::CreateFullscreen(dev, assets,
                                                 {.vertex_shader = "assets/a",
                                                  .fragment_shader = "assets/a",
                                                  .block_sizes = {.push_constants = 64u}})
                    .has_value());
  }

  TEST_CASE("Cooked forward PBR sidecars agree with the engine structs") {
    Assets assets;
    if (!MountCookedShaders(assets))
      return;
    const std::array<std::string_view, 2> paths = {"assets/shaders/forward_pbr.vertex",
                                                   "assets/shaders/forward_pbr.fragment"};
    const auto result =
        ValidateShaderBlockSizes({}, assets, paths,
                                 {.push_constants = sizeof(gfx_3d::ForwardDrawPush),
                                  .uniform_blocks = {{"FrameUBO", sizeof(gfx_3d::FrameUniforms)}}});
    if (!result) {
      FAIL_CHECK(result.error().message);
    }
  }

  TEST_CASE("Cooked instance and object structs have the engine's fields at the engine's offsets") {
    Assets assets;
    if (!MountCookedShaders(assets))
      return;
    using gfx_3d::GpuInstanceData;
    using gfx_3d::GpuObjectData;
    const std::map<std::string, std::size_t> instance = {
        {"model", offsetof(GpuInstanceData, model)},
        {"prev_model", offsetof(GpuInstanceData, prev_model)},
        {"object_index", offsetof(GpuInstanceData, object_index)},
        {"vertex_stream_slot", offsetof(GpuInstanceData, vertex_stream_slot)},
        {"prev_skinned_vb_slot", offsetof(GpuInstanceData, prev_skinned_vb_slot)},
        {"flags", offsetof(GpuInstanceData, flags)}};
    const std::map<std::string, std::size_t> object = {
        {"model", offsetof(GpuObjectData, model)},
        {"prevModel", offsetof(GpuObjectData, prev_model)},
        {"baseColor", offsetof(GpuObjectData, base_color)},
        {"emissiveColor", offsetof(GpuObjectData, emissive_color)},
        {"materialParams", offsetof(GpuObjectData, material_params)},
        {"texSlots", offsetof(GpuObjectData, tex_slots)},
        {"meta", offsetof(GpuObjectData, meta)}};
    const auto bytes = assets.ReadBytes("assets/shaders/depth_velocity.vertex.spv");
    REQUIRE(bytes.has_value());
    std::vector<u32> words(bytes->size() / sizeof(u32));
    std::memcpy(words.data(), bytes->data(), words.size() * sizeof(u32));
    CHECK(SpirvStructOffsets(words, "GpuInstanceData") == instance);
    CHECK(SpirvStructOffsets(words, "GpuObjectData") == object);
  }

  TEST_CASE("ShaderPipeline creates Material, Fullscreen, Compute and supports hot-reload") {
    auto dev_res = rhi::RhiDevice::Create({});
    if (!dev_res) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
      REQUIRE_MESSAGE(dev_res.has_value(),
                      "Null RHI RhiDevice::Create failed: ", dev_res.error().message);
#else
      MESSAGE("Skipping: no RHI device: ", dev_res.error().message);
      return;
#endif
    }
    auto &dev = **dev_res;

    Assets assets;
    if (!MountCookedShaders(assets))
      return;

    auto mat_res =
        ShaderPipeline::CreateMaterial(dev, assets,
                                       {
                                           .vertex_shader = "assets/shaders/forward_pbr.vertex",
                                           .fragment_shader = "assets/shaders/forward_pbr.fragment",
                                           .blend_mode = MaterialBlendMode::Additive,
                                           .debug_name = "TestCustomMaterial",
                                       });
    REQUIRE(mat_res.has_value());
    CHECK(mat_res->IsValid());
    CHECK_FALSE(mat_res->IsCompute());

    auto fs_res = ShaderPipeline::CreateFullscreen(
        dev, assets,
        {
            .vertex_shader = "assets/shaders/tonemap_post.vertex",
            .fragment_shader = "assets/shaders/tonemap_post.fragment",
            .blend_mode = FullscreenBlendMode::AlphaBlend,
            .debug_name = "TestCustomFullscreen",
        });
    REQUIRE(fs_res.has_value());
    CHECK(fs_res->IsValid());
    CHECK_FALSE(fs_res->IsCompute());

    auto cs_res =
        ShaderPipeline::CreateCompute(dev, assets,
                                      {
                                          .compute_shader = "assets/shaders/hzb_build.compute",
                                          .debug_name = "TestCustomCompute",
                                      });
    REQUIRE(cs_res.has_value());
    CHECK(cs_res->IsValid());
    CHECK(cs_res->IsCompute());

#if defined(MOSAIC_HAS_FILE_WATCHER)
    /* Hot-reload: valid updated SPIR-V swaps handle; corrupt SPIR-V preserves old handle. */
    ScopedTempDir watch_dir;
    const std::filesystem::path watched_fs = watch_dir.path / "tonemap_post.fragment.spv";
    const auto src_bytes = assets.ReadBytes("assets/shaders/tonemap_post.fragment.spv");
    REQUIRE(src_bytes.has_value());
    WriteBytes(watched_fs, src_bytes->data(), src_bytes->size());

    ShaderHotReloader reloader;
    REQUIRE(reloader.WatchDirectory(watch_dir.path).has_value());
    fs_res->AttachHotReload(reloader, dev);

    const rhi::PipelineHandle prev_handle = fs_res->Handle();
    auto reload_ok = reloader.ReloadFileNow(dev, "tonemap_post.fragment");
    REQUIRE(reload_ok.has_value());
    CHECK(*reload_ok == true);
    CHECK(fs_res->IsValid());
    CHECK(fs_res->Handle() != prev_handle);

    const rhi::PipelineHandle stable_handle = fs_res->Handle();
    const std::array<u32, 5> bad_spv = {0x12345678u, 0u, 0u, 1u, 0u};
    WriteBytes(watched_fs, bad_spv.data(), sizeof(bad_spv));
    auto reload_bad = reloader.ReloadFileNow(dev, "tonemap_post.fragment");
    CHECK_FALSE(reload_bad.has_value());
    CHECK(fs_res->IsValid());
    CHECK(fs_res->Handle() == stable_handle);

    reloader.Clear();
#endif
    cs_res->Destroy(dev);
    fs_res->Destroy(dev);
    mat_res->Destroy(dev);
    CHECK_FALSE(fs_res->IsValid());
  }

#if defined(MOSAIC_HAS_FILE_WATCHER) && defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
  TEST_CASE("Hot reload follows a moved pipeline, spares recorded work and ends with Destroy") {
    auto dev_res = rhi::RhiDevice::Create({});
    if (!dev_res) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
      REQUIRE_MESSAGE(dev_res.has_value(),
                      "Null RHI RhiDevice::Create failed: ", dev_res.error().message);
#else
      MESSAGE("Skipping: no RHI device: ", dev_res.error().message);
      return;
#endif
    }
    auto &dev = **dev_res;
    const test::StubShaders shaders;
    auto created = ShaderPipeline::CreateCompute(
        dev, shaders.Get(), {.compute_shader = "assets/shaders/hzb_build.compute"});
    REQUIRE(created.has_value());

    ScopedTempDir dir;
    const std::array<u32, 5> spv = {0x07230203u, 0x00010500u, 0u, 1u, 0u};
    WriteBytes(dir.path / "hzb_build.compute.spv", spv.data(), sizeof(spv));
    ShaderHotReloader reloader;
    REQUIRE(reloader.WatchDirectory(dir.path).has_value());
    created->AttachHotReload(reloader, dev);
    ShaderPipeline moved = std::move(*created);

    auto encoder = dev.BeginCommands(rhi::QueueType::Graphics);
    REQUIRE(encoder.has_value());
    const rhi::PipelineHandle before = moved.Handle();
    REQUIRE(encoder->BindPipeline(before).has_value());
    const auto reloaded = reloader.ReloadFileNow(dev, "hzb_build.compute");
    REQUIRE(reloaded.has_value());
    CHECK(*reloaded);
    CHECK(moved.Handle() != before);
    /* The replaced pipeline is only released once the work that bound it is done. */
    CHECK(dev.Submit(std::move(*encoder)).has_value());

    moved.Destroy(dev);
    CHECK_FALSE(reloader.ReloadFileNow(dev, "hzb_build.compute").has_value());
  }

  TEST_CASE("ShaderPipeline releases its pipeline when destroyed or assigned over") {
    auto dev_res = rhi::RhiDevice::Create({});
    if (!dev_res) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
      REQUIRE_MESSAGE(dev_res.has_value(),
                      "Null RHI RhiDevice::Create failed: ", dev_res.error().message);
#else
      MESSAGE("Skipping: no RHI device: ", dev_res.error().message);
      return;
#endif
    }
    auto &dev = **dev_res;
    const test::StubShaders shaders;
    const ComputePipelineDesc desc{.compute_shader = "assets/shaders/hzb_build.compute"};
    rhi::PipelineHandle first;
    rhi::PipelineHandle second;
    {
      auto a = ShaderPipeline::CreateCompute(dev, shaders.Get(), desc);
      auto b = ShaderPipeline::CreateCompute(dev, shaders.Get(), desc);
      REQUIRE((a && b));
      first = a->Handle();
      second = b->Handle();
      *a = std::move(*b);
      CHECK_FALSE(dev.Destroy(first).has_value());
    }
    CHECK_FALSE(dev.Destroy(second).has_value());
  }
#endif

} /* TEST_SUITE("ShaderPipeline") */
