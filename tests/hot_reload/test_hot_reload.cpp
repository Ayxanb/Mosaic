/* End to end: real shared libraries swapped under a running App. */

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>

#include <mosaic/app/app.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/ecs/registry_freeze.hpp>
#include <mosaic/modules/hot_reload.hpp>
#include <mosaic/platform/shared_library.hpp>
#include <mosaic/serialize/hot_reload_binding.hpp>
#include <mosaic/serialize/type_registry.hpp>

#include "host_types.hpp"

using namespace mosaic;
namespace fs = std::filesystem;

namespace {

struct Host {
  std::optional<App> app;
  ecs::EcsRuntime runtime;
  serialize::TypeRegistry types;
  hot_test::Controls controls;
  fs::path dir;
  fs::path library;

  explicit Host(const char *name) {
    AppConfig config;
    config.worker_threads = 2u;
    config.install_crash_handler = false;
    config.log_to_console = true;
    auto created = App::Create(config);
    REQUIRE(created);
    app.emplace(std::move(*created));
    REQUIRE(runtime.AttachTo(*app));
    REQUIRE(app->Provide(&runtime));
    REQUIRE(app->Provide(&types));
    REQUIRE(app->Provide(&controls));
    REQUIRE(types.Register<hot_test::Score>("host.score", "Score", "Test"));
    REQUIRE(types.Register<hot_test::Marker>("host.marker", "Marker", "Test"));
    REQUIRE(types.Register<hot_test::Flag>("host.flag", "Flag", "Test"));
    (void)ecs::ComponentIdFor<hot_test::Stray>();

    dir = fs::temp_directory_path() / name;
    std::error_code error;
    fs::remove_all(dir, error);
    fs::create_directories(dir);
    library = dir / ("game" MOSAIC_HOT_MODULE_SUFFIX);
  }

  /* Overwrites the library the loader watches, as a rebuild would. */
  void Publish(const char *build) const {
    const fs::path built =
        fs::path(MOSAIC_HOT_MODULE_DIR) / (std::string(build) + MOSAIC_HOT_MODULE_SUFFIX);
    std::error_code error;
    fs::copy_file(built, library, fs::copy_options::overwrite_existing, error);
    REQUIRE_MESSAGE(!error, built.string(), ": ", error.message());
  }

  [[nodiscard]] u32 ShadowCount(const char *extension) const {
    u32 count = 0u;
    for (const auto &entry : fs::directory_iterator(dir)) {
      if (entry.path().filename().string().find(".hot.") != std::string::npos &&
          entry.path().extension() == extension)
        ++count;
    }
    return count;
  }

  void Step() { REQUIRE(app->StepFixed(1.0 / 60.0)); }

  template <typename T>
  [[nodiscard]] T *Field(ecs::Entity entity, const char *type_name, const char *field_name) {
    const serialize::ComponentTypeDesc *type = types.Find(type_name);
    if (!type)
      return nullptr;
    const serialize::ComponentFieldDesc *field = type->FindField(std::string_view(field_name));
    void *component = type->get(runtime.GetWorld(), entity);
    if (!field || !component)
      return nullptr;
    return reinterpret_cast<T *>(static_cast<u8 *>(component) + field->offset);
  }
};

} /* namespace */

TEST_CASE("a module DLL hot-reloads with its ECS state and host data intact") {
  Host host("mosaic_hot_reload_e2e");
  ecs::World &world = host.runtime.GetWorld();

  const ecs::Entity player = world.Create();
  world.Add<hot_test::Score>(player);
  ecs::AddTransform(world, player).position = {1.0f, 2.0f, 3.0f};
  const ecs::Entity bystander = world.Create();
  ecs::AddTransform(world, bystander).position = {4.0f, 5.0f, 6.0f};

  ShadowCopyModuleLoader loader;
  const ModuleId module_id = host.app->AllocateModuleId();
  REQUIRE(serialize::BindEcsHotReload(loader, host.runtime, host.types, module_id));
  ecs::FreezeRegistries();

  host.Publish("hot_module_v1");
  std::ofstream(host.dir / "game.pdb") << "symbols";
  const VoidResult loaded = loader.LoadOrReload(host.library.string(), &*host.app);
  REQUIRE_MESSAGE(loaded, loaded.error().message);
  CHECK(ecs::RegistriesFrozen());
  CHECK(loader.CurrentRevision() == 1u);
  CHECK(host.ShadowCount(".pdb") == 1u);

  host.Step();
  host.Step();
  CHECK(world.Get<hot_test::Score>(player).total == 2);
  REQUIRE(host.Field<i32>(player, "hot_module.health", "armor"));
  *host.Field<i32>(player, "hot_module.health", "hp") = 42;
  *host.Field<f32>(player, "hot_module.poisoned", "seconds") = 9.0f;
  world.Get<hot_test::Marker>(player).value = 11;

  const auto check_state = [&](i32 hp) {
    CHECK(world.IsValid(player));
    CHECK(world.IsValid(bystander));
    CHECK(world.EntityCount() == 2u);
    CHECK(world.Get<ecs::TransformComponent>(player).position.y == 2.0f);
    CHECK(world.Get<ecs::TransformComponent>(bystander).position.z == 6.0f);
    REQUIRE(host.Field<i32>(player, "hot_module.health", "hp"));
    CHECK(*host.Field<i32>(player, "hot_module.health", "hp") == hp);
    REQUIRE(host.Field<f32>(player, "hot_module.poisoned", "seconds"));
    CHECK(*host.Field<f32>(player, "hot_module.poisoned", "seconds") == 9.0f);
    CHECK(world.Get<hot_test::Marker>(player).value == 11);
    CHECK(world.Has<hot_test::Flag>(player));
  };

  /* New behaviour, changed fields: matching fields survive, new ones default. */
  host.Publish("hot_module_v2");
  const VoidResult reloaded = loader.LoadOrReload(host.library.string(), &*host.app);
  REQUIRE_MESSAGE(reloaded, reloaded.error().message);
  CHECK(loader.CurrentRevision() == 2u);
  CHECK(loader.ReloadCount() == 2u);
  /* The old image is unmapped, or Windows could not have deleted its copy. */
  CHECK(host.ShadowCount(MOSAIC_HOT_MODULE_SUFFIX) == 1u);
  check_state(42);
  CHECK(host.Field<i32>(player, "hot_module.health", "armor") == nullptr);
  REQUIRE(host.Field<f32>(player, "hot_module.health", "shield"));
  CHECK(*host.Field<f32>(player, "hot_module.health", "shield") == 5.0f);
  host.Step();
  CHECK(world.Get<hot_test::Score>(player).total == 12);

  /* Only the running build's hook is left. */
  host.controls.score_added = 0u;
  const ecs::Entity extra = world.Create();
  world.Add<hot_test::Score>(extra);
  CHECK(host.controls.score_added == 2u);
  world.Destroy(extra);

  SUBCASE("a library with another ABI hash is refused and the old one keeps running") {
    host.Publish("hot_module_bad_abi");
    const VoidResult refused = loader.LoadOrReload(host.library.string(), &*host.app);
    REQUIRE_FALSE(refused);
    CHECK(refused.error().message.find("ABI hash mismatch") != std::string::npos);
  }

  SUBCASE("a library that fails to load is rolled back") {
    host.controls.fail_revision = 1u;
    host.Publish("hot_module_v1");
    REQUIRE_FALSE(loader.LoadOrReload(host.library.string(), &*host.app));
  }

  SUBCASE("unregistered component storage owned by module code blocks the reload") {
    host.controls.add_stray = true;
    host.Publish("hot_module_v1");
    /* This build creates the Stray storage; the next swap would strand it. */
    const VoidResult first = loader.LoadOrReload(host.library.string(), &*host.app);
    REQUIRE_MESSAGE(first, first.error().message);
    host.Publish("hot_module_v2");
    const VoidResult refused = loader.LoadOrReload(host.library.string(), &*host.app);
    REQUIRE_FALSE(refused);
    CHECK(refused.error().message.find("not registered") != std::string::npos);
    CHECK(loader.CurrentRevision() == 1u);
    CHECK(world.Get<hot_test::Stray>(player).value == 3);
    loader.Unload(&*host.app);
    CHECK_FALSE(world.Has<hot_test::Stray>(player));
    ecs::UnfreezeRegistries();
    return;
  }

  CHECK(loader.CurrentRevision() == 2u);
  CHECK(host.ShadowCount(MOSAIC_HOT_MODULE_SUFFIX) == 1u);
  check_state(42);
  host.Step();
  CHECK(world.Get<hot_test::Score>(player).total == 22);

  loader.Unload(&*host.app);
  CHECK_FALSE(loader.IsLoaded());
  CHECK(host.types.Find("hot_module.health") == nullptr);
  CHECK(host.ShadowCount(MOSAIC_HOT_MODULE_SUFFIX) == 0u);
  CHECK(host.ShadowCount(".pdb") == 0u);
  host.Step();
  CHECK(world.Get<hot_test::Score>(player).total == 22);
  CHECK(world.Get<hot_test::Marker>(player).value == 11);
  host.controls.score_added = 0u;
  world.Add<hot_test::Score>(world.Create());
  CHECK(host.controls.score_added == 0u);
  world.Destroy(player);
  ecs::UnfreezeRegistries();
}

TEST_CASE("a library named relative to the working directory loads") {
  Host host("mosaic_hot_reload_relative");
  ShadowCopyModuleLoader loader;
  const ModuleId module_id = host.app->AllocateModuleId();
  REQUIRE(serialize::BindEcsHotReload(loader, host.runtime, host.types, module_id));
  host.Publish("hot_module_v1");

  const fs::path before = fs::current_path();
  fs::current_path(host.dir);
  const VoidResult loaded = loader.LoadOrReload(host.library.filename().string(), &*host.app);
  fs::current_path(before);
  REQUIRE_MESSAGE(loaded, loaded.error().message);
  loader.Unload(&*host.app);
}

TEST_CASE("a loader destroyed without Unload leaves the module mapped and working") {
  Host host("mosaic_hot_reload_leak");
  ecs::World &world = host.runtime.GetWorld();
  const ecs::Entity player = world.Create();
  world.Add<hot_test::Score>(player);
  {
    ShadowCopyModuleLoader loader;
    const ModuleId module_id = host.app->AllocateModuleId();
    REQUIRE(serialize::BindEcsHotReload(loader, host.runtime, host.types, module_id));
    host.Publish("hot_module_v1");
    REQUIRE(loader.LoadOrReload(host.library.string(), &*host.app));
    CHECK_FALSE(loader.LoadOrReload(host.library.string(), nullptr));
  }
  host.Step();
  CHECK(world.Get<hot_test::Score>(player).total == 1);
}

TEST_CASE("a module whose on_unload fails stays mapped") {
  Host host("mosaic_hot_reload_stuck");
  ShadowCopyModuleLoader loader;
  const ModuleId module_id = host.app->AllocateModuleId();
  REQUIRE(serialize::BindEcsHotReload(loader, host.runtime, host.types, module_id));
  host.Publish("hot_module_v1");
  REQUIRE(loader.LoadOrReload(host.library.string(), &*host.app));
  REQUIRE(host.controls.revision != nullptr);

  host.controls.fail_unload = true;
  loader.Unload(&*host.app);
  CHECK_FALSE(loader.IsLoaded());
  CHECK(host.controls.revision() == 1u);
}

TEST_CASE("AddressInLibrary stays valid after cwd change and unlinking the image") {
  const fs::path dir = fs::temp_directory_path() / "mosaic_addr_in_lib_test";
  std::error_code ec;
  fs::remove_all(dir, ec);
  REQUIRE(fs::create_directories(dir, ec));

  const fs::path built =
      fs::path(MOSAIC_HOT_MODULE_DIR) / (std::string("hot_module_v1") + MOSAIC_HOT_MODULE_SUFFIX);
  const fs::path copy_path = dir / (std::string("ephemeral") + MOSAIC_HOT_MODULE_SUFFIX);
  fs::copy_file(built, copy_path, fs::copy_options::overwrite_existing, ec);
  REQUIRE_FALSE(ec);

  const fs::path prev_cwd = fs::current_path(ec);
  REQUIRE_FALSE(ec);
  struct CwdGuard {
    fs::path prev;
    ~CwdGuard() {
      std::error_code restore_ec;
      fs::current_path(prev, restore_ec);
    }
  } cwd_guard{prev_cwd};

  /* Load using a relative path so path-based RTLD_NOLOAD would break on cwd change. */
  fs::current_path(dir, ec);
  REQUIRE_FALSE(ec);
  platform::LibHandle lib =
      platform::LoadSharedLibrary(std::string("./ephemeral") + MOSAIC_HOT_MODULE_SUFFIX);
  REQUIRE(lib != nullptr);

  void *sym = platform::GetSymbol(lib, "mosaic_hot_reload_query");
  REQUIRE(sym != nullptr);
  const auto *host_fn = reinterpret_cast<const void *>(&platform::AddressInLibrary);
  CHECK(platform::AddressInLibrary(lib, sym));
  CHECK_FALSE(platform::AddressInLibrary(lib, host_fn));

  /* Change working directory and unlink the backing .so on POSIX while mapped. */
  fs::current_path(prev_cwd, ec);
  REQUIRE_FALSE(ec);
#if !defined(MOSAIC_PLATFORM_WINDOWS)
  CHECK(fs::remove(copy_path, ec));
  CHECK_FALSE(fs::exists(copy_path, ec));
#endif
  CHECK(platform::AddressInLibrary(lib, sym));
  CHECK_FALSE(platform::AddressInLibrary(lib, host_fn));

  platform::UnloadSharedLibrary(lib);
  fs::remove_all(dir, ec);
}

TEST_CASE("concurrent loaders sharing a directory only sweep their own stem shadows") {
  const fs::path dir = fs::temp_directory_path() / "mosaic_multi_loader_sweep";
  std::error_code ec;
  fs::remove_all(dir, ec);
  REQUIRE(fs::create_directories(dir, ec));

  const fs::path built_v1 =
      fs::path(MOSAIC_HOT_MODULE_DIR) / (std::string("hot_module_v1") + MOSAIC_HOT_MODULE_SUFFIX);
  const fs::path built_v2 =
      fs::path(MOSAIC_HOT_MODULE_DIR) / (std::string("hot_module_v2") + MOSAIC_HOT_MODULE_SUFFIX);
  const fs::path mod_a = dir / (std::string("mod_a") + MOSAIC_HOT_MODULE_SUFFIX);
  const fs::path mod_b = dir / (std::string("mod_b") + MOSAIC_HOT_MODULE_SUFFIX);
  fs::copy_file(built_v1, mod_a, fs::copy_options::overwrite_existing, ec);
  REQUIRE_FALSE(ec);
  fs::copy_file(built_v2, mod_b, fs::copy_options::overwrite_existing, ec);
  REQUIRE_FALSE(ec);

  /* Seed an orphaned shadow for mod_b to confirm mod_b still sweeps its own stem. */
  const fs::path orphan_b = dir / (std::string("mod_b.hot.1000-2000-1") + MOSAIC_HOT_MODULE_SUFFIX);
  std::ofstream(orphan_b, std::ios::binary) << "stale";

  ShadowCopyModuleLoader loader_a;
  ShadowCopyModuleLoader loader_b;
  REQUIRE(loader_a.LoadOrReload(mod_a.string(), nullptr));
  REQUIRE(loader_b.LoadOrReload(mod_b.string(), nullptr));

  u32 mod_a_shadows = 0u;
  u32 mod_b_shadows = 0u;
  for (const auto &entry : fs::directory_iterator(dir)) {
    const std::string name = entry.path().filename().string();
    if (name.starts_with("mod_a.hot.") && entry.path().extension() == MOSAIC_HOT_MODULE_SUFFIX)
      ++mod_a_shadows;
    if (name.starts_with("mod_b.hot.") && entry.path().extension() == MOSAIC_HOT_MODULE_SUFFIX)
      ++mod_b_shadows;
  }
  CHECK(mod_a_shadows == 1u);
  CHECK(mod_b_shadows == 1u);
  CHECK_FALSE(fs::exists(orphan_b, ec));

  loader_a.Unload(nullptr);
  loader_b.Unload(nullptr);
  fs::remove_all(dir, ec);
}

TEST_CASE("on_unload cleans up after a load that failed") {
  Host host("mosaic_hot_reload_fail_onload");
  ShadowCopyModuleLoader loader;
  const ModuleId module_id = host.app->AllocateModuleId();
  REQUIRE(serialize::BindEcsHotReload(loader, host.runtime, host.types, module_id));

  host.controls.fail_revision = 1u;
  host.controls.unload_calls = 0u;
  host.Publish("hot_module_v1");

  const VoidResult failed = loader.LoadOrReload(host.library.string(), &*host.app);
  REQUIRE_FALSE(failed);
  CHECK(failed.error().message == "load refused by the test");
  CHECK(host.controls.unload_calls == 1u);
  CHECK_FALSE(loader.IsLoaded());
  CHECK(host.ShadowCount(MOSAIC_HOT_MODULE_SUFFIX) == 0u);
  CHECK(host.types.Find("hot_module.health") == nullptr);

  /* The same when on_load succeeds and after_reload fails. */
  host.controls.fail_revision = 0u;
  host.controls.unload_calls = 0u;
  ReloadHooks hooks{};
  hooks.module_id = module_id;
  hooks.before_unload = [&](App &, void *image) {
    mosaic::ecs::detail::WorldAccess::RemoveHooksIf(
        host.runtime.GetWorld(),
        [](const void *code, void *lib) { return platform::AddressInLibrary(lib, code); }, image);
    host.runtime.UnregisterModule(module_id);
    host.types.UnregisterModule(module_id);
  };
  hooks.after_reload = [](App &) -> VoidResult {
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "after_reload refused"});
  };
  loader.SetHooks(std::move(hooks));
  const VoidResult after_failed = loader.LoadOrReload(host.library.string(), &*host.app);
  REQUIRE_FALSE(after_failed);
  CHECK(after_failed.error().message == "after_reload refused");
  CHECK(host.controls.unload_calls == 1u);
  CHECK_FALSE(loader.IsLoaded());
}

TEST_CASE("Toolchain ABI hash is deterministic and rejects mismatches") {
  CHECK(kToolchainAbiHash != 0u);
  CHECK(ComputeToolchainAbiHash() == kToolchainAbiHash);
  CHECK(VerifyToolchainAbi(kToolchainAbiHash).has_value());
  const VoidResult bad = VerifyToolchainAbi(kToolchainAbiHash ^ 1u);
  REQUIRE_FALSE(bad.has_value());
  CHECK(bad.error().category == ErrorCategory::InvalidArgument);
  CHECK(bad.error().message.find("Toolchain ABI hash mismatch") != std::string::npos);
}
