#include <doctest.h>
#include <mosaic/app/app.hpp>
#include <mosaic/assets/pack_manifest.hpp>
#include <mosaic/assets/zip_pack.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/modules/hot_reload.hpp>
#include <mosaic/platform/process.hpp>
#include <mosaic/base/inplace_function.hpp>
#include <mosaic/base/json.hpp>
#include <mosaic/core/cvar.hpp>
#include <mosaic/platform/filesystem.hpp>
#include <mosaic/spatial/spatial_hash_3d.hpp>
#if defined(MOSAIC_ENABLE_ECS) && MOSAIC_ENABLE_ECS
#include <mosaic/ai/crowd_agent.hpp>
#include <mosaic/ai/local_avoidance.hpp>
#include <mosaic/base/reflect.hpp>
#include <mosaic/ecs/command_buffer.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/reflect_codec.hpp>
#include <mosaic/ecs/resource_context.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/serialize/component_metadata.hpp>
#endif
#include <atomic>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#if defined(MOSAIC_ENABLE_ECS) && MOSAIC_ENABLE_ECS
struct AuditCodecPayload {
  std::string label;
  std::vector<mosaic::u32> values;
  mosaic::u32 count = 0u;
};
REFLECT_COMPONENT(::AuditCodecPayload, label, values, count)
#endif

using namespace mosaic;

TEST_CASE("App CVars have independent values and pinned lookups") {
  AppConfig cfg{};
  cfg.serial_mode = true;
  auto first = App::Create(cfg);
  auto second = App::Create(cfg);
  REQUIRE(first.has_value());
  REQUIRE(second.has_value());
  auto *a = first->Query<cvar::CVarRegistry>();
  auto *b = second->Query<cvar::CVarRegistry>();
  REQUIRE(a != nullptr);
  REQUIRE(b != nullptr);
  for (cvar::CVarRegistry *vars : {a, b})
    REQUIRE(vars->Register<f32>("test.bias", "Test", "General", 4.0f, 0.0f, 16.0f));
  auto value = a->Find("test.bias");
  REQUIRE(value != nullptr);
  REQUIRE(value->SetF64(10));
  CHECK(b->Find("test.bias")->AsF64() == 4);
  a->Unregister("test.bias");
  CHECK_FALSE(a->Find("test.bias"));
  REQUIRE(first->Shutdown().has_value());
  CHECK(value->AsF64() == 10);
  CHECK(second->Shutdown().has_value());
}

TEST_CASE("String CVar reads are snapshots during writes and deregistration") {
  cvar::CVarRegistry vars;
  REQUIRE(vars.Register<std::string>("test", "Test", "General", "abc", "", ""));
  auto value = vars.Find("test");
  REQUIRE(value != nullptr);
  std::thread writer([value] {
    for (int i = 0; i < 1000; i++)
      if (!value->FromString(i % 2 ? "abc" : "def"))
        return;
  });
  vars.Unregister("test");
  bool valid = true;
  for (int i = 0; i < 1000; i++) {
    auto snapshot = value->ToString();
    valid &= (snapshot == "abc" || snapshot == "def");
  }
  writer.join();
  CHECK(valid);
}

TEST_CASE("CVar registration and file I/O report what failed") {
  cvar::CVarRegistry vars;
  REQUIRE(vars.Register<i32>("test.count", "Test", "General", 1, 0, 8));
  const VoidResult duplicate = vars.Register<i32>("test.count", "Test", "General", 1, 0, 8);
  REQUIRE_FALSE(duplicate.has_value());
  CHECK(duplicate.error().message.find("test.count") != std::string::npos);
  CHECK_FALSE(vars.Find("test.count")->FromString("many").has_value());

  const auto dir = std::filesystem::temp_directory_path();
  const VoidResult missing = vars.LoadFromFile(dir / "no_such_cvars.json");
  REQUIRE_FALSE(missing.has_value());
  CHECK(missing.error().category == ErrorCategory::FileNotFound);

  const auto file = dir / "bad_cvars.json";
  REQUIRE(platform::fs::WriteTextFile(file, R"({"test.count": "many"})"));
  const VoidResult rejected = vars.LoadFromFile(file);
  REQUIRE_FALSE(rejected.has_value());
  CHECK(rejected.error().category == ErrorCategory::ParseFailure);
  CHECK(rejected.error().message.find("test.count") != std::string::npos);
  CHECK(vars.Find("test.count")->AsF64() == 1);

  CHECK_FALSE(vars.SaveToFile(file / "child.json").has_value());
  REQUIRE(vars.SaveToFile(file));
  REQUIRE(vars.LoadFromFile(file));
  std::filesystem::remove(file);
}

TEST_CASE("Saved CVars keep their exact value and replace the file atomically") {
  cvar::CVarRegistry vars;
  REQUIRE(vars.Register<f32>("test.small", "value", "test", 0.0f, 0.0f, 0.0f).has_value());
  REQUIRE(vars.Register<f64>("test.wide", "value", "test", 0.0, 0.0, 0.0).has_value());
  REQUIRE(vars.Find("test.small")->SetF64(static_cast<f64>(1.0e-7f)).has_value());
  REQUIRE(vars.Find("test.wide")->SetF64(1234.000000123456).has_value());
  const std::filesystem::path file =
      std::filesystem::temp_directory_path() / "mosaic_cvar_roundtrip.json";
  REQUIRE(vars.SaveToFile(file).has_value());
  vars.ResetAllToDefaults();
  REQUIRE(vars.LoadFromFile(file).has_value());
  CHECK(vars.Find("test.small")->AsF64() == static_cast<f64>(1.0e-7f));
  CHECK(vars.Find("test.wide")->AsF64() == 1234.000000123456);

  /* A directory where the temporary file goes: an atomic save fails and leaves the old file. */
  std::filesystem::path blocker = file;
  blocker += ".tmp";
  std::filesystem::create_directories(blocker);
  std::string before;
  std::string after;
  REQUIRE(platform::fs::ReadTextFile(file, &before).has_value());
  REQUIRE(vars.Find("test.wide")->SetF64(2.0).has_value());
  CHECK_FALSE(vars.SaveToFile(file).has_value());
  REQUIRE(platform::fs::ReadTextFile(file, &after).has_value());
  CHECK(after == before);
  std::filesystem::remove(blocker);
  std::filesystem::remove(file);
}

TEST_CASE("CVar rejects non-finite registration bounds and assignment writes") {
  cvar::CVarRegistry vars;
  const f32 nan32 = std::numeric_limits<f32>::quiet_NaN();
  const f32 inf32 = std::numeric_limits<f32>::infinity();
  const f64 nan64 = std::numeric_limits<f64>::quiet_NaN();
  const f64 inf64 = std::numeric_limits<f64>::infinity();

  CHECK_FALSE(vars.Register<f32>("bad.nan_init", "d", "c", nan32, 0.0f, 1.0f).has_value());
  CHECK_FALSE(vars.Register<f32>("bad.inf_low", "d", "c", 0.5f, -inf32, 1.0f).has_value());
  CHECK_FALSE(vars.Register<f32>("bad.inf_high", "d", "c", 0.5f, 0.0f, inf32).has_value());
  CHECK_FALSE(vars.Register<f64>("bad.nan_init64", "d", "c", nan64, 0.0, 1.0).has_value());
  CHECK_FALSE(vars.Register<f64>("bad.inf_low64", "d", "c", 0.5, -inf64, 1.0).has_value());
  CHECK_FALSE(vars.Register<f64>("bad.inf_high64", "d", "c", 0.5, 0.0, inf64).has_value());
  CHECK(vars.Count() == 0u);

  cvar::CVar<f32> fvar("local.f32", "d", "c", 2.5f, 0.0f, 10.0f,
                       cvar::CVarFlags::Save | cvar::CVarFlags::Clamp);
  fvar = nan32;
  CHECK(fvar.Value() == doctest::Approx(2.5f));
  fvar = inf32;
  CHECK(fvar.Value() == doctest::Approx(2.5f));
  fvar = -inf32;
  CHECK(fvar.Value() == doctest::Approx(2.5f));
  fvar = 20.0f;
  CHECK(fvar.Value() == doctest::Approx(10.0f));

  cvar::CVar<f64> dvar("local.f64", "d", "c", 3.5, 0.0, 10.0,
                       cvar::CVarFlags::Save | cvar::CVarFlags::Clamp);
  dvar = nan64;
  CHECK(dvar.Value() == doctest::Approx(3.5));
  dvar = inf64;
  CHECK(dvar.Value() == doctest::Approx(3.5));
  dvar = -inf64;
  CHECK(dvar.Value() == doctest::Approx(3.5));
}

TEST_CASE("CVarRegistry SaveToFile and LoadFromFile release registry mutex before virtual calls") {
  cvar::CVarRegistry vars;
  REQUIRE(vars.Register<std::string>("io.label", "label", "test", "alpha", "", "").has_value());
  REQUIRE(vars.Register<f64>("io.scale", "scale", "test", 1.5, 0.0, 10.0).has_value());

  const std::filesystem::path file =
      std::filesystem::temp_directory_path() / "mosaic_cvar_concurrent_io.json";
  REQUIRE(vars.SaveToFile(file).has_value());

  auto label_var = vars.Find("io.label");
  REQUIRE(label_var != nullptr);

  std::atomic<bool> stop{false};
  std::thread mutator([&] {
    for (int i = 0; i < 200 && !stop.load(std::memory_order_acquire); ++i) {
      (void)label_var->FromString((i % 2 == 0) ? "alpha" : "beta");
      (void)vars.Register<i32>("io.ephemeral", "tmp", "test", i, 0, 1000, cvar::CVarFlags::None);
      vars.Unregister("io.ephemeral");
    }
  });

  for (int i = 0; i < 40; ++i) {
    CHECK(vars.SaveToFile(file).has_value());
    CHECK(vars.LoadFromFile(file).has_value());
  }
  stop.store(true, std::memory_order_release);
  mutator.join();

  const std::string final_label = label_var->ToString();
  CHECK((final_label == "alpha" || final_label == "beta"));
  std::filesystem::remove(file);
}

TEST_CASE("Bounded parsing rejects excessive nesting and wrapping priorities") {
  CHECK(JsonValue::Parse("[[0]]").has_value());
  CHECK_FALSE(JsonValue::Parse(std::string(1024, '[') + "0" + std::string(1024, ']')).has_value());
  const std::string prefix =
      R"json({"id":"valid","version":"1.0.0","host_api":"[1.0.0, 2.0.0)","load_order":)json";
  CHECK(ParsePackManifest(prefix + "-1}").has_value());
  CHECK_FALSE(ParsePackManifest(prefix + "18446744073709551615}").has_value());
}

TEST_CASE("Invalid bounds never enter spatial buckets") {
  spatial::SpatialHash3D hash(spatial::SpatialHash3DConfig{.cell_size = 1.0f});
  hash.Insert(1u, world::AABB{.min = glm::vec3(2), .max = glm::vec3(1)});
  hash.Insert(2u, world::AABB{.min = glm::vec3(0),
                              .max = glm::vec3(std::numeric_limits<float>::quiet_NaN())});
  CHECK(hash.Count() == 0u);
}

TEST_CASE("Null callback and file output pointers are rejected") {
  void (*fn)() = nullptr;
  InplaceFunction<void()> f(fn);
  CHECK_FALSE(static_cast<bool>(f));
  const VoidResult read = platform::ReadFileAs<u32>(nullptr, "unused");
  REQUIRE_FALSE(read.has_value());
  CHECK(read.error().category == ErrorCategory::InvalidArgument);
}

TEST_CASE("Negative pack fixtures exercise production parsers") {
  const auto root =
      mosaic::PathFromUtf8<std::filesystem::path>(platform::GetExecutablePath()).parent_path() /
      "fixtures" / "negative";
  std::string text;
  REQUIRE(platform::fs::ReadTextFile(root / "bad_manifest.json", &text).has_value());
  CHECK_FALSE(ParsePackManifest(text).has_value());
  for (auto file : {"corrupt_eocd.zip", "zip_slip.zip"}) {
    REQUIRE(std::filesystem::exists(root / file));
    CHECK_FALSE(ZipPack::Open((root / file).string()).has_value());
  }
  Assets assets;
  REQUIRE(assets.MountDirectory("negative", root.string(), 0).has_value());
  for (auto file : {"deep_patch.json", "truncated_patch.json"}) {
    REQUIRE(assets.ReadBytes(file).has_value());
    CHECK_FALSE(assets.ResolvePatchedJson(file, 16).has_value());
  }
}

TEST_CASE("ShadowCopyModuleLoader sweeps hyphenated shadow filenames") {
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path tmp_dir = fs::temp_directory_path(ec) / "mosaic_audit_shadow_sweep";
  REQUIRE_FALSE(ec);
  fs::remove_all(tmp_dir, ec);
  REQUIRE(fs::create_directories(tmp_dir, ec));

  const auto touch = [](const fs::path &p) {
    std::ofstream out(p, std::ios::binary);
    out << "stub";
  };

  const fs::path hyphen_so = tmp_dir / "game.hot.1734000000-140737488355328-1.so";
  const fs::path hyphen_dll = tmp_dir / "mod.hot.987654321-4096-2.dll";
  const fs::path legacy_so = tmp_dir / "legacy.hot.42.so";
  const fs::path real_lib = tmp_dir / "game.so";
  const fs::path non_lib = tmp_dir / "notes.hot.123-456-1.txt";

  touch(hyphen_so);
  touch(hyphen_dll);
  touch(legacy_so);
  touch(real_lib);
  touch(non_lib);

  const u32 removed = ShadowCopyModuleLoader::SweepOrphanedShadows(tmp_dir.string());
  CHECK(removed == 3u);
  CHECK_FALSE(fs::exists(hyphen_so, ec));
  CHECK_FALSE(fs::exists(hyphen_dll, ec));
  CHECK_FALSE(fs::exists(legacy_so, ec));
  CHECK(fs::exists(real_lib, ec));
  CHECK(fs::exists(non_lib, ec));

  fs::remove_all(tmp_dir, ec);
}

#if defined(MOSAIC_ENABLE_ECS) && MOSAIC_ENABLE_ECS

TEST_CASE("ReflectCodec and LoadComponentsFromBlob reject truncated and corrupt payloads") {
  AuditCodecPayload src;
  src.label = "mosaic_payload";
  src.values = {11u, 22u, 33u};
  src.count = 3u;

  std::vector<u8> encoded;
  ecs::codec::WriteStruct(encoded, src);
  REQUIRE(encoded.size() > 20u);

  /* Truncated struct streams must fail instead of silently succeeding. */
  for (const std::size_t cut : {std::size_t{1u}, encoded.size() / 2u, encoded.size() - 1u}) {
    AuditCodecPayload out;
    u64 cur = 0u;
    CHECK_FALSE(ecs::codec::ReadStruct(encoded.data(), cut, cur, out));
  }

  /* Corrupting an inner string length past its enclosing field frame must fail. */
  std::vector<u8> corrupt_inner = encoded;
  /* Layout: [u16 field_count][u64 hash][u8 tag][u32 field_len][u32 str_len]... */
  constexpr std::size_t kFirstFieldPayloadOffset = 2u + 8u + 1u + 4u;
  REQUIRE(corrupt_inner.size() >= kFirstFieldPayloadOffset + 4u);
  const u32 bogus_str_len = 9999u;
  std::memcpy(corrupt_inner.data() + kFirstFieldPayloadOffset, &bogus_str_len, 4u);
  {
    AuditCodecPayload out;
    u64 cur = 0u;
    CHECK_FALSE(ecs::codec::ReadStruct(corrupt_inner.data(), corrupt_inner.size(), cur, out));
  }

  /* LoadComponentsFromBlob must reject bad version and truncated payloads. */
  ecs::World world;
  const ecs::Entity e = world.Create();
  world.Add<AuditCodecPayload>(e) = src;
  const auto desc = serialize::DescribeComponent<AuditCodecPayload>(
      "audit.codec_payload", "AuditCodecPayload", "Audit", 0u);

  std::vector<u8> blob;
  serialize::SaveComponentsToBlob(world, desc, blob);
  REQUIRE(blob.size() > 32u);

  ecs::World target_world;
  const ecs::Entity target_e = target_world.Create();
  REQUIRE(target_e == e);

  CHECK(serialize::LoadComponentsFromBlob(target_world, desc,
                                          std::span<const u8>(blob.data(), 8u)) == 0u);
  CHECK(serialize::LoadComponentsFromBlob(
            target_world, desc, std::span<const u8>(blob.data(), blob.size() - 1u)) == 0u);

  std::vector<u8> bad_version = blob;
  const u32 invalid_ver = 0xDEADBEEFu;
  std::memcpy(bad_version.data(), &invalid_ver, 4u);
  CHECK(serialize::LoadComponentsFromBlob(target_world, desc, bad_version) == 0u);
  CHECK_FALSE(target_world.Has<AuditCodecPayload>(target_e));
}

TEST_CASE("LocalAvoidance and CrowdAgent guard NaN inputs and detect large-radius neighbors") {
  const f32 nan = std::numeric_limits<f32>::quiet_NaN();

  /* LocalAvoidanceSolver: NaN agent must not produce NaN or poison neighbors. */
  {
    std::vector<ai::AvoidanceAgent> agents(2u);
    agents[0].position = glm::vec3(nan, 0.0f, nan);
    agents[0].velocity = glm::vec3(nan, 0.0f, 0.0f);
    agents[0].preferred_velocity = glm::vec3(nan, 0.0f, 1.0f);
    agents[0].radius = nan;
    agents[0].max_speed = 4.0f;

    agents[1].position = glm::vec3(0.0f, 0.0f, 0.0f);
    agents[1].velocity = glm::vec3(1.0f, 0.0f, 0.0f);
    agents[1].preferred_velocity = glm::vec3(1.0f, 0.0f, 0.0f);
    agents[1].radius = 0.5f;
    agents[1].max_speed = 4.0f;

    std::vector<glm::vec3> out_vel;
    ai::LocalAvoidanceSolver::ComputeVelocities(agents, out_vel);
    REQUIRE(out_vel.size() == 2u);
    for (const glm::vec3 &v : out_vel) {
      CHECK(std::isfinite(v.x));
      CHECK(std::isfinite(v.y));
      CHECK(std::isfinite(v.z));
    }
  }

  /* LocalAvoidanceSolver: overlapping large-radius agents beyond neighbor_dist
     must still be detected and separated. */
  {
    std::vector<ai::AvoidanceAgent> agents(2u);
    agents[0].position = glm::vec3(-3.0f, 0.0f, 0.0f);
    agents[0].radius = 4.0f;
    agents[0].max_speed = 5.0f;
    agents[1].position = glm::vec3(3.0f, 0.0f, 0.0f);
    agents[1].radius = 4.0f;
    agents[1].max_speed = 5.0f;

    std::vector<glm::vec3> out_vel;
    ai::AvoidanceConfig cfg;
    cfg.neighbor_dist = 3.5f;
    ai::LocalAvoidanceSolver::ComputeVelocities(agents, out_vel, cfg);
    REQUIRE(out_vel.size() == 2u);
    CHECK(out_vel[0].x < 0.0f);
    CHECK(out_vel[1].x > 0.0f);
  }

  /* CrowdAvoidanceSystem: NaN guard + large-agent radius neighbor detection. */
  {
    ecs::World world;
    const ecs::Entity bad = world.Create();
    world.Add<ecs::TransformComponent>(bad).position = glm::vec3(nan, 0.0f, nan);
    auto &bad_agent = world.Add<ai::CrowdAgentComponent>(bad);
    bad_agent.preferred_velocity = glm::vec3(nan, 0.0f, 0.0f);
    bad_agent.radius = nan;

    const ecs::Entity big_a = world.Create();
    world.Add<ecs::TransformComponent>(big_a).position = glm::vec3(-3.0f, 0.0f, 0.0f);
    auto &ca = world.Add<ai::CrowdAgentComponent>(big_a);
    ca.radius = 4.0f;
    ca.neighbor_radius = 3.0f;
    ca.max_speed = 5.0f;

    const ecs::Entity big_b = world.Create();
    world.Add<ecs::TransformComponent>(big_b).position = glm::vec3(3.0f, 0.0f, 0.0f);
    auto &cb = world.Add<ai::CrowdAgentComponent>(big_b);
    cb.radius = 4.0f;
    cb.neighbor_radius = 3.0f;
    cb.max_speed = 5.0f;

    ecs::CommandBuffer commands;
    ecs::ResourceContext resources;
    ecs::SystemContext ctx{
        .world = &world,
        .commands = commands,
        .resources = resources,
        .dt = 1.0f / 60.0f,
    };
    ai::CrowdAvoidanceSystem sys;
    sys.Execute(ctx);

    CHECK(std::isfinite(bad_agent.resolved_velocity.x));
    CHECK(std::isfinite(bad_agent.resolved_velocity.y));
    CHECK(std::isfinite(bad_agent.resolved_velocity.z));

    CHECK(std::isfinite(ca.resolved_velocity.x));
    CHECK(std::isfinite(cb.resolved_velocity.x));
    CHECK(ca.resolved_velocity.x < 0.0f);
    CHECK(cb.resolved_velocity.x > 0.0f);
    CHECK(cb.resolved_velocity.x > 0.0f);
  }
}

#endif
