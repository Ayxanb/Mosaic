#pragma once

// Loading and unloading scenes while a world keeps running.

#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/base/json.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/scene/scene.hpp>

namespace mosaic::scene {

struct LoadedSceneTag;
/// Names one Load() of a SceneLoader.
using SceneHandle = Handle<LoadedSceneTag>;

enum class SceneStatus : u8 {
  Unloaded,  // never loaded, or gone again
  Loading,   // nothing of it is in the world yet
  Loaded,    // all of it is in the world
  Failed,    // see SceneLoader::LoadError(); Unload() forgets it
  Unloading, // its entities are being destroyed
};

/// Adds scenes to a running world and takes them out again without stopping it. Reading a document,
/// parsing it and creating its entities happen on background jobs, in a world of their own. What is
/// left for Update() is to move the finished entities over, which costs little more than copying
/// their memory, and to destroy those of unloaded scenes a few at a time.
///
/// Which scenes are loaded, and when, is up to the caller: the rooms of a house, the level after
/// this one, or the surroundings of a player who moves through a large world. A scene arrives in
/// one frame, so many small ones spread the work better than a few large ones.
///
/// All functions belong to the thread that owns the world.
class MOSAIC_SCENE_API SceneLoader {
public:
  /// Returns the document for a path given to Load(). Background jobs call it, several at a time,
  /// so it must be thread-safe, as AssetDatabase::ReadText() is. It may also generate the document.
  using ReadFn = std::function<Result<JsonValue>(std::string_view path)>;

  /// `world` and `registry` must outlive the loader. The JSON functions and migrators in `registry`
  /// run on background jobs and may touch nothing but the world they are given; register no types
  /// while something is loading. `max_jobs` limits how many scenes are prepared at the same time.
  SceneLoader(ecs::World &world, const TypeRegistry &registry, ReadFn read, u32 max_jobs = 2u);
  /// Waits for running jobs. What has been loaded stays in the world.
  ~SceneLoader();
  SceneLoader(const SceneLoader &) = delete;
  SceneLoader &operator=(const SceneLoader &) = delete;

  /// Starts loading what InstantiateScene() would create from the document at `path`. `position`,
  /// in absolute metres (see ecs::World::Origin()), is added to entities without a parent. Loading
  /// the same path again gives a second copy.
  SceneHandle Load(std::string path, const glm::dvec3 &position = glm::dvec3(0.0));
  /// Destroys the entities the scene brought, as far as they still exist, or abandons the load.
  /// What the game parented to them stays, as roots. A stale handle is ignored.
  void Unload(SceneHandle scene);

  /// Unloaded for a stale handle.
  [[nodiscard]] SceneStatus Status(SceneHandle scene) const noexcept;
  /// Entities in document order and pack records of a scene that is Loaded, otherwise null. Valid
  /// until the next call that is not const.
  [[nodiscard]] const SceneLoadResult *Contents(SceneHandle scene) const noexcept;
  /// Why a scene Failed, otherwise null.
  [[nodiscard]] const Error *LoadError(SceneHandle scene) const noexcept;
  /// Whether anything is Loading or Unloading.
  [[nodiscard]] bool IsBusy() const noexcept;

  /// Call it once per frame, outside of queries and component hooks. Stops starting work after
  /// `max_milliseconds`, but brings in one finished scene and destroys some entities in any case.
  void Update(f32 max_milliseconds = 2.0f);
  /// Blocks until everything asked for so far is loaded and unloaded, for loading screens and
  /// tests.
  void Finish();

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace mosaic::scene
