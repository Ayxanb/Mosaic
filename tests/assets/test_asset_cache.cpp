#include <doctest.h>

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <chrono>
#include <filesystem>
#include <fstream>

#include <mosaic/assets/asset_cache.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/mesh_loader.hpp>
#include <mosaic/assets/procedural_mesh.hpp>
#include <mosaic/base/hash.hpp>

#include "fuzz/fuzz_mem_zip.hpp"

namespace {

struct DummyAssetTag {};

struct DummyAsset {
  std::string source_path;
  int payload = 0;
};

struct TrackedAssetTag {};

struct TrackedAsset {
  std::atomic<int> *live_instances = nullptr;
  u32 id = 0u;
  u64 checksum = 0u;

  TrackedAsset(std::atomic<int> *counter, u32 asset_id)
      : live_instances(counter), id(asset_id), checksum(mosaic::base::SplitMix64(asset_id)) {
    if (live_instances != nullptr) {
      live_instances->fetch_add(1, std::memory_order_relaxed);
    }
  }

  TrackedAsset(TrackedAsset &&other) noexcept
      : live_instances(other.live_instances), id(other.id), checksum(other.checksum) {
    other.live_instances = nullptr;
  }

  TrackedAsset &operator=(TrackedAsset &&other) noexcept {
    if (this != &other) {
      if (live_instances != nullptr) {
        live_instances->fetch_sub(1, std::memory_order_relaxed);
      }
      live_instances = other.live_instances;
      id = other.id;
      checksum = other.checksum;
      other.live_instances = nullptr;
    }
    return *this;
  }

  TrackedAsset(const TrackedAsset &) = delete;
  TrackedAsset &operator=(const TrackedAsset &) = delete;

  ~TrackedAsset() {
    if (live_instances != nullptr) {
      live_instances->fetch_sub(1, std::memory_order_relaxed);
    }
  }
};

void ValidateMeshGeometry(const mosaic::assets::LoadedMesh &mesh) {
  CHECK_FALSE(mesh.vertices.empty());
  CHECK_FALSE(mesh.indices.empty());
  CHECK(mesh.indices.size() % 3u == 0u);

  const u32 vertex_count = static_cast<u32>(mesh.vertices.size());
  for (const auto &v : mesh.vertices) {
    CHECK(std::isfinite(v.px));
    CHECK(std::isfinite(v.py));
    CHECK(std::isfinite(v.pz));
    CHECK(std::isfinite(v.nx));
    CHECK(std::isfinite(v.ny));
    CHECK(std::isfinite(v.nz));
    const f32 n_len = std::sqrt(v.nx * v.nx + v.ny * v.ny + v.nz * v.nz);
    CHECK(n_len == doctest::Approx(1.0f).epsilon(1e-3f));
  }

  for (const u32 idx : mesh.indices) {
    CHECK(idx < vertex_count);
  }
}

} /* namespace */

TEST_SUITE("AssetCache") {

  TEST_CASE("GetOrLoad hit/miss, refcount release, stale generation, "
            "Invalidate, Clear, and error propagation") {
    mosaic::assets::AssetCache<DummyAssetTag, DummyAsset> cache;
    CHECK(cache.LiveCount() == 0u);

    int load_calls = 0;
    auto loader = [&](std::string_view path) -> mosaic::Result<DummyAsset> {
      ++load_calls;
      return DummyAsset{std::string(path), load_calls * 10};
    };

    /* Cache miss followed by cache hit. */
    auto r1 = cache.GetOrLoad("textures/albedo", loader);
    REQUIRE(r1.has_value());
    const auto h1 = *r1;
    CHECK(h1.IsValid());
    CHECK(load_calls == 1);
    CHECK(cache.LiveCount() == 1u);
    REQUIRE(cache.Get(h1) != nullptr);
    CHECK(cache.Get(h1)->source_path == "textures/albedo");
    CHECK(cache.Get(h1)->payload == 10);

    auto r2 = cache.GetOrLoad("textures/albedo", loader);
    REQUIRE(r2.has_value());
    const auto h2 = *r2;
    CHECK(h2 == h1);
    CHECK(load_calls == 1);
    CHECK(cache.LiveCount() == 1u);

    auto previous = cache.Get(h1);
    REQUIRE(cache.Update(h1, [](DummyAsset &asset) { asset.payload = 42; }));
    CHECK(previous->payload == 10);
    CHECK(cache.Get(h2)->payload == 42);

    /* Refcount release: first release keeps entry alive; second evicts it. */
    CHECK(cache.Release(h1));
    CHECK(cache.LiveCount() == 1u);
    CHECK(cache.Get(h2) != nullptr);

    CHECK(cache.Release(h2));
    CHECK(cache.LiveCount() == 0u);
    CHECK(cache.Get(h2) == nullptr);
    CHECK_FALSE(cache.Update(h2, [](DummyAsset &) {}));

    /* Releasing an evicted or default-invalid handle returns false. */
    CHECK_FALSE(cache.Release(h2));
    CHECK_FALSE(cache.Release(mosaic::Handle<DummyAssetTag>{}));

    /* Reloading reuses the freed slot with a bumped generation. */
    auto r3 = cache.GetOrLoad("textures/albedo", loader);
    REQUIRE(r3.has_value());
    const auto h3 = *r3;
    CHECK(load_calls == 2);
    CHECK(h3.index == h1.index);
    CHECK(h3.version != h1.version);
    CHECK(cache.Get(h1) == nullptr);
    CHECK_FALSE(cache.Release(h1));
    REQUIRE(cache.Get(h3) != nullptr);
    CHECK(cache.Get(h3)->payload == 20);

    /* Invalidate drops path mapping so next GetOrLoad reloads fresh data. */
    CHECK(cache.Invalidate("textures/albedo"));
    CHECK_FALSE(cache.Invalidate("textures/albedo"));
    CHECK(cache.Get(h3) != nullptr);

    auto r4 = cache.GetOrLoad("textures/albedo", loader);
    REQUIRE(r4.has_value());
    const auto h4 = *r4;
    CHECK(load_calls == 3);
    CHECK(h4 != h3);
    CHECK(cache.LiveCount() == 2u);
    REQUIRE(cache.Get(h4) != nullptr);
    CHECK(cache.Get(h4)->payload == 30);

    /* Releasing the old pre-invalidation handle does not disturb h4. */
    CHECK(cache.Release(h3));
    CHECK(cache.LiveCount() == 1u);
    CHECK(cache.Get(h3) == nullptr);
    REQUIRE(cache.Get(h4) != nullptr);
    CHECK(cache.Get(h4)->payload == 30);

    /* Loader errors propagate and are not cached. */
    auto failing_loader = [](std::string_view) -> mosaic::Result<DummyAsset> {
      return std::unexpected(mosaic::Error{mosaic::ErrorCategory::FileNotFound, "missing asset"});
    };
    auto err_res = cache.GetOrLoad("textures/missing", failing_loader);
    CHECK_FALSE(err_res.has_value());
    CHECK(err_res.error().category == mosaic::ErrorCategory::FileNotFound);
    CHECK(cache.LiveCount() == 1u);

    auto recovered = cache.GetOrLoad("textures/missing", loader);
    REQUIRE(recovered.has_value());
    CHECK(cache.LiveCount() == 2u);

    /* Clear evicts all live entries and invalidates all prior handles. */
    cache.Clear();
    CHECK(cache.LiveCount() == 0u);
    CHECK(cache.Get(h4) == nullptr);
    CHECK(cache.Get(*recovered) == nullptr);
  }

  TEST_CASE("AssetLease pins asset lifetime across Release and Clear") {
    std::atomic<int> live_instances{0};
    mosaic::assets::AssetCache<TrackedAssetTag, TrackedAsset> cache;

    auto res =
        cache.GetOrLoad("meshes/hero", [&](std::string_view) -> mosaic::Result<TrackedAsset> {
          return TrackedAsset{&live_instances, 77u};
        });
    REQUIRE(res.has_value());
    CHECK(live_instances.load(std::memory_order_relaxed) == 1);

    mosaic::assets::AssetLease<TrackedAsset> lease = cache.Get(*res);
    REQUIRE(static_cast<bool>(lease));
    REQUIRE(lease != nullptr);
    CHECK(lease.get() != nullptr);
    CHECK(lease->id == 77u);
    CHECK((*lease).checksum == mosaic::base::SplitMix64(77u));

    /* Evicting from the cache does not destroy the asset while lease exists. */
    CHECK(cache.Release(*res));
    CHECK(cache.LiveCount() == 0u);
    CHECK(cache.Get(*res) == nullptr);
    CHECK(live_instances.load(std::memory_order_relaxed) == 1);
    CHECK(lease->id == 77u);
    CHECK((*lease).checksum == mosaic::base::SplitMix64(77u));

    /* Dropping the lease finally destroys the pinned asset. */
    lease.reset();
    CHECK_FALSE(static_cast<bool>(lease));
    CHECK(lease == nullptr);
    CHECK(live_instances.load(std::memory_order_relaxed) == 0);

    /* Also verify Clear() respects active leases. */
    auto res2 =
        cache.GetOrLoad("meshes/prop", [&](std::string_view) -> mosaic::Result<TrackedAsset> {
          return TrackedAsset{&live_instances, 99u};
        });
    REQUIRE(res2.has_value());
    auto lease2 = cache.Get(*res2);
    REQUIRE(lease2);
    cache.Clear();
    CHECK(cache.LiveCount() == 0u);
    CHECK(live_instances.load(std::memory_order_relaxed) == 1);
    CHECK(lease2->id == 99u);
    lease2.reset();
    CHECK(live_instances.load(std::memory_order_relaxed) == 0);
  }

  TEST_CASE("AssetCache concurrent Get leases survive concurrent Release, "
            "Invalidate, and Clear") {
    using Cache = mosaic::assets::AssetCache<TrackedAssetTag, TrackedAsset>;
    using Handle = Cache::Handle;

    std::atomic<int> live_instances{0};
    std::atomic<u32> next_id{1u};
    Cache cache;

    constexpr int kSlotCount = 8;
    std::atomic<u64> published_handles[kSlotCount]{};
    std::atomic<bool> stop{false};
    std::atomic<u64> leases_verified{0u};
    std::atomic<u64> corruption_detected{0u};

    auto pack_handle = [](Handle h) -> u64 {
      return (static_cast<u64>(h.version) << 32u) | static_cast<u64>(h.index);
    };
    auto unpack_handle = [](u64 packed) -> Handle {
      return Handle{static_cast<u32>(packed & 0xFFFFFFFFull), static_cast<u32>(packed >> 32u)};
    };

    /* Seed initial handles. */
    for (int i = 0; i < kSlotCount; ++i) {
      const std::string path = "assets/stress_" + std::to_string(i);
      auto r = cache.GetOrLoad(path, [&](std::string_view) -> mosaic::Result<TrackedAsset> {
        const u32 id = next_id.fetch_add(1u, std::memory_order_relaxed);
        return TrackedAsset{&live_instances, id};
      });
      REQUIRE(r.has_value());
      published_handles[i].store(pack_handle(*r), std::memory_order_release);
    }

    /* Reader threads continuously acquire RAII leases and dereference them
       while evictors concurrently release/invalidate/clear slots. */
    constexpr int kReaderThreads = 4;
    std::vector<std::thread> readers;
    readers.reserve(kReaderThreads);
    for (int t = 0; t < kReaderThreads; ++t) {
      readers.emplace_back([&, t]() {
        u32 idx = static_cast<u32>(t);
        while (!stop.load(std::memory_order_acquire)) {
          const Handle h =
              unpack_handle(published_handles[idx % kSlotCount].load(std::memory_order_acquire));
          if (auto lease = cache.Get(h)) {
            const u32 id = lease->id;
            const u64 expected = mosaic::base::SplitMix64(id);
            if (id == 0u || lease->checksum != expected) {
              corruption_detected.fetch_add(1u, std::memory_order_relaxed);
            }
            leases_verified.fetch_add(1u, std::memory_order_relaxed);
          }
          ++idx;
        }
      });
    }

    /* Writer/evictor thread churns GetOrLoad, Release, Invalidate, and Clear. */
    std::thread evictor([&]() {
      /* A busy machine may start the readers late; without them nothing overlaps. */
      while (leases_verified.load(std::memory_order_relaxed) == 0u) {
        std::this_thread::yield();
      }
      for (int iter = 0; iter < 400; ++iter) {
        const int slot = iter % kSlotCount;
        const std::string path = "assets/stress_" + std::to_string(slot);
        const Handle old_h = unpack_handle(published_handles[slot].load(std::memory_order_acquire));

        if ((iter % 3) == 0) {
          cache.Invalidate(path);
        }
        cache.Release(old_h);

        auto fresh = cache.GetOrLoad(path, [&](std::string_view) -> mosaic::Result<TrackedAsset> {
          const u32 id = next_id.fetch_add(1u, std::memory_order_relaxed);
          return TrackedAsset{&live_instances, id};
        });
        if (fresh.has_value()) {
          published_handles[slot].store(pack_handle(*fresh), std::memory_order_release);
        }

        if ((iter % 64) == 63) {
          cache.Clear();
          for (int i = 0; i < kSlotCount; ++i) {
            const std::string p = "assets/stress_" + std::to_string(i);
            auto r = cache.GetOrLoad(p, [&](std::string_view) -> mosaic::Result<TrackedAsset> {
              const u32 id = next_id.fetch_add(1u, std::memory_order_relaxed);
              return TrackedAsset{&live_instances, id};
            });
            if (r.has_value()) {
              published_handles[i].store(pack_handle(*r), std::memory_order_release);
            }
          }
        }
      }
      stop.store(true, std::memory_order_release);
    });

    evictor.join();
    for (auto &th : readers) {
      th.join();
    }

    cache.Clear();
    CHECK(corruption_detected.load(std::memory_order_relaxed) == 0u);
    CHECK(leases_verified.load(std::memory_order_relaxed) > 0u);
    CHECK(cache.LiveCount() == 0u);
    CHECK(live_instances.load(std::memory_order_relaxed) == 0);
  }

  TEST_CASE("Invalidate during a load leaves nothing cached") {
    mosaic::assets::AssetCache<DummyAssetTag, DummyAsset> cache;
    cache.SetByteBudget(1024);
    int loads = 0;
    const auto first = cache.GetOrLoad("a", [&](std::string_view) -> mosaic::Result<DummyAsset> {
      ++loads;
      CHECK(cache.Invalidate("a"));
      return DummyAsset{"a", 1};
    });
    REQUIRE(first.has_value());
    CHECK(cache.Get(*first)->payload == 1);
    const auto second = cache.GetOrLoad("a", [&](std::string_view) -> mosaic::Result<DummyAsset> {
      ++loads;
      return DummyAsset{"a", 2};
    });
    REQUIRE(second.has_value());
    CHECK(loads == 2);
    CHECK(cache.Get(*second)->payload == 2);
    CHECK(cache.Release(*first));
    CHECK(cache.CachedCount() == 1u);
  }

  TEST_CASE("AssetCache deduplicates concurrent GetOrLoad calls on the same virtual path") {
    mosaic::assets::AssetCache<DummyAssetTag, DummyAsset> cache;
    std::atomic<int> loader_calls{0};
    constexpr int kThreads = 8;
    std::vector<mosaic::Handle<DummyAssetTag>> handles(kThreads);
    std::vector<std::thread> threads;
    threads.reserve(kThreads);

    for (int i = 0; i < kThreads; ++i) {
      threads.emplace_back([&, i]() {
        auto res = cache.GetOrLoad(
            "textures/shared.ktx2",
            [&](std::string_view path) -> mosaic::Result<DummyAsset> {
              loader_calls.fetch_add(1, std::memory_order_relaxed);
              std::this_thread::sleep_for(std::chrono::milliseconds(15));
              return DummyAsset{std::string(path), 777};
            },
            4096ull);
        REQUIRE(res.has_value());
        handles[static_cast<std::size_t>(i)] = *res;
      });
    }
    for (auto &th : threads) {
      th.join();
    }

    CHECK(loader_calls.load(std::memory_order_relaxed) == 1);
    CHECK(cache.LiveCount() == 1u);
    CHECK(cache.TotalBytes() == 4096ull);
    for (int i = 1; i < kThreads; ++i) {
      CHECK(handles[static_cast<std::size_t>(i)] == handles[0]);
    }
    for (int i = 0; i < kThreads; ++i) {
      CHECK(cache.Release(handles[static_cast<std::size_t>(i)]));
    }
    CHECK(cache.LiveCount() == 0u);
    CHECK(cache.TotalBytes() == 0ull);
  }

  TEST_CASE(
      "AssetCache LRU byte budget retains dormant entries and evicts oldest unreferenced first") {
    mosaic::assets::AssetCache<DummyAssetTag, DummyAsset> cache;
    cache.SetByteBudget(200ull);
    CHECK(cache.ByteBudget() == 200ull);

    int load_calls = 0;
    auto loader = [&](std::string_view path) -> mosaic::Result<DummyAsset> {
      ++load_calls;
      return DummyAsset{std::string(path), load_calls};
    };

    auto h_a = cache.GetOrLoad("a.tex", loader, 100ull);
    auto h_b = cache.GetOrLoad("b.tex", loader, 100ull);
    REQUIRE(h_a.has_value());
    REQUIRE(h_b.has_value());
    CHECK(cache.TotalBytes() == 200ull);

    /* Release both: under budget, so both stay cached as dormant LRU entries. */
    CHECK(cache.Release(*h_a));
    CHECK(cache.Release(*h_b));
    CHECK(cache.LiveCount() == 0u);
    CHECK(cache.CachedCount() == 2u);
    CHECK(cache.TotalBytes() == 200ull);
    /* Released handles are invalidated immediately. */
    CHECK(cache.Get(*h_a) == nullptr);

    /* Touching "a.tex" via GetOrLoad revives it without reloading and makes it MRU. */
    auto h_a2 = cache.GetOrLoad("a.tex", loader, 100ull);
    REQUIRE(h_a2.has_value());
    CHECK(load_calls == 2);
    CHECK(cache.Release(*h_a2));

    /* Loading "c.tex" (100B) pushes total to 300B > 200B: "b.tex" (LRU) is evicted. */
    auto h_c = cache.GetOrLoad("c.tex", loader, 100ull);
    REQUIRE(h_c.has_value());
    CHECK(load_calls == 3);
    CHECK(cache.TotalBytes() == 200ull);
    CHECK(cache.CachedCount() == 2u);

    /* "a.tex" is still cached (no reload); "b.tex" was evicted (reloads). */
    auto h_a3 = cache.GetOrLoad("a.tex", loader, 100ull);
    REQUIRE(h_a3.has_value());
    CHECK(load_calls == 3);
    CHECK(cache.Release(*h_a3));

    /* Explicit EvictToBudget(100) evicts dormant "a.tex", leaving pinned "c.tex". */
    CHECK(cache.EvictToBudget(100ull) == 1u);
    CHECK(cache.TotalBytes() == 100ull);
    CHECK(cache.LiveCount() == 1u);
    CHECK(cache.Release(*h_c));
    CHECK(cache.EvictToBudget(0ull) == 1u);
    CHECK(cache.TotalBytes() == 0ull);
  }

  TEST_CASE("Assets::MountPackSet resolves dependency order and rejects duplicates or conflicts") {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "mosaic_test_mount_pack_set";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "base", ec);
    fs::create_directories(root / "mod_a", ec);
    fs::create_directories(root / "mod_conflict", ec);

    {
      std::ofstream(root / "base" / "pack.json")
          << R"json({"id":"base","version":"1.0.0","host_api":"[1.0.0, 2.0.0)","load_order":0})json";
      std::ofstream(root / "base" / "cfg.json") << R"({"val":1,"from":"base"})";

      std::ofstream(root / "mod_a" / "pack.json")
          << R"json({"id":"mod_a","version":"1.0.0","host_api":"[1.0.0, 2.0.0)","load_order":0,"deps":["base"]})json";
      std::ofstream(root / "mod_a" / "cfg.json") << R"({"val":2})";

      std::ofstream(root / "mod_conflict" / "pack.json")
          << R"json({"id":"mod_conflict","version":"1.0.0","host_api":"[1.0.0, 2.0.0)","conflicts":["mod_a"]})json";
    }

    const std::string p_base = (root / "base").string();
    const std::string p_mod_a = (root / "mod_a").string();
    const std::string p_conflict = (root / "mod_conflict").string();

    /* Pass mod_a before base; MountPackSet must resolve base -> mod_a. */
    mosaic::Assets assets;
    const std::vector<std::string_view> paths = {p_mod_a, p_base};
    auto mounted = assets.MountPackSet(paths, mosaic::SemVer{1, 0, 0});
    REQUIRE(mounted.has_value());
    REQUIRE(mounted->size() == 2u);
    CHECK((*mounted)[0].id == "base");
    CHECK((*mounted)[1].id == "mod_a");

    auto patched = assets.ResolvePatchedJson("cfg.json");
    REQUIRE(patched.has_value());
    const mosaic::JsonView cfg = patched->value.View();
    CHECK(cfg.Find("val").value_or(mosaic::JsonView{}).AsI64().value_or(0) == 2);
    CHECK(cfg.Find("from").value_or(mosaic::JsonView{}).AsString().value_or("") == "base");

    /* Duplicate pack_id is rejected cleanly. */
    auto dup = assets.MountPack(p_base, mosaic::SemVer{1, 0, 0});
    CHECK_FALSE(dup.has_value());

    /* Conflicting pack set is rejected atomically. */
    mosaic::Assets conflict_assets;
    const std::vector<std::string_view> conflict_paths = {p_base, p_mod_a, p_conflict};
    CHECK_FALSE(conflict_assets.MountPackSet(conflict_paths, mosaic::SemVer{1, 0, 0}).has_value());

    fs::remove_all(root, ec);
  }

  TEST_CASE("Assets::MountPackSet lets a dependent override its dependency at any load_order") {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "mosaic_test_mount_pack_priority";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "base", ec);
    fs::create_directories(root / "mod" / "data", ec);
    fs::create_directories(root / "late", ec);
    /* The dependency has the higher load_order and the longer mount prefix. */
    std::ofstream(root / "base" / "pack.json")
        << R"json({"id":"base","version":"1.0.0","host_api":"[1.0.0, 2.0.0)","load_order":50,"mount_prefix":"data"})json";
    std::ofstream(root / "base" / "cfg.txt") << "base";
    std::ofstream(root / "base" / "late.txt") << "base";
    std::ofstream(root / "mod" / "pack.json")
        << R"json({"id":"mod","version":"1.0.0","host_api":"[1.0.0, 2.0.0)","load_order":0,"deps":["base"]})json";
    std::ofstream(root / "mod" / "data" / "cfg.txt") << "mod";
    std::ofstream(root / "mod" / "data" / "late.txt") << "mod";
    /* Independent packs still rank by load_order. */
    std::ofstream(root / "late" / "pack.json")
        << R"json({"id":"late","version":"1.0.0","host_api":"[1.0.0, 2.0.0)","load_order":60,"mount_prefix":"data"})json";
    std::ofstream(root / "late" / "late.txt") << "late";

    const std::string p_base = (root / "base").string();
    const std::string p_mod = (root / "mod").string();
    const std::string p_late = (root / "late").string();
    mosaic::Assets assets;
    const std::vector<std::string_view> paths = {p_late, p_mod, p_base};
    REQUIRE(assets.MountPackSet(paths, mosaic::SemVer{1, 0, 0}).has_value());
    CHECK(assets.ReadText("data/cfg.txt").value_or("") == "mod");
    CHECK(assets.ReadText("data/late.txt").value_or("") == "late");

    fs::remove_all(root, ec);
  }

} /* TEST_SUITE("AssetCache") */

TEST_SUITE("MeshAssets") {

  TEST_CASE("MeshVertex and MeshSkinWeight match GPU interleaved layouts") {
    using mosaic::assets::MeshSkinWeight;
    using mosaic::assets::MeshVertex;
    static_assert(sizeof(MeshVertex) == 48u);
    static_assert(sizeof(MeshSkinWeight) == 12u);
    CHECK(offsetof(MeshVertex, px) == 0u);
    CHECK(offsetof(MeshVertex, nx) == 12u);
    CHECK(offsetof(MeshVertex, u) == 24u);
    CHECK(offsetof(MeshVertex, tx) == 32u);

    mosaic::assets::LoadedMesh mesh{};
    CHECK(mesh.skin_weights.empty());
    CHECK_FALSE(mesh.skeleton.has_value());
    CHECK(mesh.clips.empty());
  }

  TEST_CASE("Procedural mesh primitives produce valid geometry, unit normals, "
            "and in-bounds indices") {
    const auto box = mosaic::assets::MakeBoxMesh();
    CHECK(box.vertices.size() >= 24u);
    CHECK(box.indices.size() == 36u);
    ValidateMeshGeometry(box);

    const auto plane = mosaic::assets::MakePlaneMesh();
    CHECK(plane.vertices.size() >= 4u);
    CHECK(plane.indices.size() >= 6u);
    ValidateMeshGeometry(plane);

    const auto sphere = mosaic::assets::MakeSphereMesh();
    CHECK(sphere.vertices.size() >= 16u);
    CHECK(sphere.indices.size() >= 24u);
    ValidateMeshGeometry(sphere);

    const auto cylinder = mosaic::assets::MakeCylinderMesh();
    CHECK(cylinder.vertices.size() >= 16u);
    CHECK(cylinder.indices.size() >= 24u);
    ValidateMeshGeometry(cylinder);
  }

} /* TEST_SUITE("MeshAssets") */

TEST_CASE("Procedural meshes follow the glTF texture and tangent convention") {
  using mosaic::assets::LoadedMesh;
  for (const LoadedMesh &mesh :
       {mosaic::assets::MakeBoxMesh(), mosaic::assets::MakePlaneMesh(),
        mosaic::assets::MakeSphereMesh(), mosaic::assets::MakeCylinderMesh()}) {
    u32 wrong = 0u;
    for (size_t i = 0u; i + 2u < mesh.indices.size(); i += 3u) {
      const auto &a = mesh.vertices[mesh.indices[i]];
      const auto &b = mesh.vertices[mesh.indices[i + 1u]];
      const auto &c = mesh.vertices[mesh.indices[i + 2u]];
      const f32 du1 = b.u - a.u, dv1 = b.v - a.v, du2 = c.u - a.u, dv2 = c.v - a.v;
      const f32 det = du1 * dv2 - du2 * dv1;
      const f32 e1[3] = {b.px - a.px, b.py - a.py, b.pz - a.pz};
      const f32 e2[3] = {c.px - a.px, c.py - a.py, c.pz - a.pz};
      f32 along_u[3], along_v[3];
      for (int k = 0; k < 3; ++k) {
        along_u[k] = (e1[k] * dv2 - e2[k] * dv1) / det;
        along_v[k] = (e2[k] * du1 - e1[k] * du2) / det;
      }
      for (const auto *v : {&a, &b, &c}) {
        /* The bitangent (N x T) * w points up in the image, against +v; T follows +u. */
        const f32 bitangent[3] = {(v->ny * v->tz - v->nz * v->ty) * v->tw,
                                  (v->nz * v->tx - v->nx * v->tz) * v->tw,
                                  (v->nx * v->ty - v->ny * v->tx) * v->tw};
        const f32 tangent[3] = {v->tx, v->ty, v->tz};
        f32 up = 0.0f;
        f32 right = 0.0f;
        for (int k = 0; k < 3; ++k) {
          up -= bitangent[k] * along_v[k];
          right += tangent[k] * along_u[k];
        }
        if (up <= 0.0f || right <= 0.0f)
          ++wrong;
      }
    }
    CHECK(wrong == 0u);
  }
}

TEST_CASE("Assets::MountZipMemory reads and patches without disk I/O") {
  using Entry = mosaic::fuzz::MemZipEntry;
  const std::string_view base_doc = R"({"hp":100,"tags":["a"]})";
  const std::string_view mod_doc = R"({"hp":150,"tags":{"$append":["b"]}})";
  auto as_bytes = [](std::string_view sv) {
    return std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t *>(sv.data()),
                                         sv.size());
  };
  const std::array<Entry, 1> base_entries{{{"data.json", as_bytes(base_doc)}}};
  const std::array<Entry, 1> mod_entries{{{"data.json", as_bytes(mod_doc)}}};
  const auto base_zip = mosaic::fuzz::MakeStoredZip(base_entries);
  const auto mod_zip = mosaic::fuzz::MakeStoredZip(mod_entries);

  mosaic::Assets assets;
  CHECK_FALSE(assets.MountZipMemory("", base_zip).has_value());
  const std::array<std::uint8_t, 4> garbage{1u, 2u, 3u, 4u};
  CHECK_FALSE(assets.MountZipMemory("bad", garbage).has_value());
  REQUIRE(assets.MountZipMemory("base", base_zip, 0).has_value());
  REQUIRE(assets.MountZipMemory("mod", mod_zip, 10).has_value());

  const auto text = assets.ReadText("data.json");
  REQUIRE(text.has_value());
  CHECK(*text == mod_doc);

  const auto patched = assets.ResolvePatchedJson("data.json");
  REQUIRE(patched.has_value());
  CHECK(patched->applied_packs.size() == 2u);
  const auto hp = patched->value.Find("hp");
  REQUIRE(hp.has_value());
  CHECK(hp->AsI64().value_or(-1) == 150);
  const auto tags = patched->value.Find("tags");
  REQUIRE(tags.has_value());
  REQUIRE(tags->IsArray());
  CHECK(tags->Size() == 2u);
}
