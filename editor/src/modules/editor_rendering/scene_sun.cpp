#include "modules/editor_rendering/scene_sun.hpp"

#include <memory>
#include <utility>
#include <vector>

#include <glm/gtc/quaternion.hpp>
#include <glm/trigonometric.hpp>

#include <mosaic/app/app.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/transforms.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/gfx_3d/components.hpp>
#include <mosaic/serialize/type_registry.hpp>

#include "modules/editor_core/entity_commands.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/selection.hpp"

namespace mosaic::editor {

namespace {

// As gfx_3d::EcsRenderSync picks it, and else one that is off, so that it can be turned up again.
[[nodiscard]] ecs::Entity FindSun(const ecs::World &world) {
  ecs::Entity off = ecs::InvalidEntity;
  for (auto [entity, light] : world.View<const ecs::LightComponent>()) {
    if (light.type != rhi::LightType::DIRECTIONAL || !light.enabled) {
      continue;
    }
    if (light.intensity > 0.0f) {
      return entity;
    }
    off = entity;
  }
  return off;
}

[[nodiscard]] bool HasLight(const ecs::World &world) {
  for ([[maybe_unused]] auto [entity, light] : world.View<const ecs::LightComponent>()) {
    return true;
  }
  return false;
}

[[nodiscard]] glm::quat WorldRotation(const ecs::World &world, ecs::Entity entity) {
  glm::vec3 position(0.0f);
  glm::quat rotation(1.0f, 0.0f, 0.0f, 0.0f);
  glm::vec3 scale(1.0f);
  if (const auto *matrices = world.TryGetConst<ecs::WorldTransformComponent>(entity)) {
    world::DecomposeTRS(matrices->world, position, rotation, scale);
  }
  return rotation;
}

/// The pose and the light of the sun entity as one step that merges with the next one.
class SetSun final : public EditCommand {
public:
  SetSun(EditId id, std::unique_ptr<EditCommand> pose, std::unique_ptr<EditCommand> light)
      : key_(0x53554E0000000000ull ^ static_cast<u64>(id)), pose_(std::move(pose)),
        light_(std::move(light)) {}

  [[nodiscard]] std::string_view Label() const noexcept override { return "Set Sun"; }

  [[nodiscard]] VoidResult Apply() override {
    MOSAIC_TRY(pose_->Apply());
    if (VoidResult applied = light_->Apply(); !applied) {
      (void)pose_->Revert();
      return applied;
    }
    return {};
  }

  [[nodiscard]] VoidResult Revert() override {
    MOSAIC_TRY(light_->Revert());
    if (VoidResult reverted = pose_->Revert(); !reverted) {
      (void)light_->Apply();
      return reverted;
    }
    return {};
  }

  [[nodiscard]] u64 MergeKey() const noexcept override { return key_; }

  [[nodiscard]] bool MergeWith(const EditCommand &next) override {
    const auto &other = static_cast<const SetSun &>(next);
    return pose_->MergeWith(*other.pose_) && light_->MergeWith(*other.light_);
  }

private:
  u64 key_ = 0u;
  std::unique_ptr<EditCommand> pose_;
  std::unique_ptr<EditCommand> light_;
};

} // namespace

SceneSun ReadSceneSun(App &app) {
  const ecs::World &world = std::as_const(*app.Query<SceneDocument>()).World();
  const ecs::Entity entity = FindSun(world);
  SceneSun sun{};
  if (entity == ecs::InvalidEntity) {
    if (HasLight(world)) {
      sun.source = SceneSun::Source::Missing;
      sun.settings.intensity = 0.0f;
    } else if (const auto *view = app.Query<ViewSettings>()) {
      sun.settings = view->environment.sun;
    }
    return sun;
  }
  const auto &light = *world.TryGetConst<ecs::LightComponent>(entity);
  const glm::vec2 angles = SunAngles(WorldRotation(world, entity) * glm::vec3(0.0f, 0.0f, 1.0f));
  sun.source = SceneSun::Source::Entity;
  sun.settings = {.azimuth_degrees = angles.x,
                  .elevation_degrees = angles.y,
                  .color = light.color,
                  .intensity = light.intensity};
  if (const auto *name = world.TryGetConst<ecs::NameComponent>(entity)) {
    sun.name = name->name;
  }
  return sun;
}

VoidResult SetSceneSun(App &app, const SunSettings &sun) {
  SceneDocument &document = *app.Query<SceneDocument>();
  const ecs::World &world = std::as_const(document).World();
  const ecs::Entity entity = FindSun(world);
  if (entity == ecs::InvalidEntity) {
    if (auto *view = app.Query<ViewSettings>(); view != nullptr && !HasLight(world)) {
      view->environment.sun = sun;
    }
    return {};
  }
  EntityDirectory &directory = *app.Query<EntityDirectory>();
  const serialize::TypeRegistry &registry = *app.Query<serialize::TypeRegistry>();
  const EditContext ctx{document, directory, *app.Query<SelectionService>(), registry};
  const EditId id = directory.IdOf(entity);
  const auto *type = registry.Find("light");
  const auto *transform = world.TryGetConst<ecs::TransformComponent>(entity);
  if (type == nullptr || transform == nullptr) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "The sun has no transform to turn"});
  }

  // The light shines along -Z, so +Z points at the sun.
  const glm::quat turned =
      glm::angleAxis(glm::radians(sun.azimuth_degrees), glm::vec3(0.0f, 1.0f, 0.0f)) *
      glm::angleAxis(glm::radians(-sun.elevation_degrees), glm::vec3(1.0f, 0.0f, 0.0f));
  const glm::quat parent =
      WorldRotation(world, entity) * glm::inverse(glm::normalize(transform->rotation));
  const LocalPose before{transform->position, transform->rotation, transform->scale};
  LocalPose after = before;
  after.rotation = glm::normalize(glm::inverse(parent) * turned);

  MOSAIC_TRY_ASSIGN(JsonValue light_before, type->write_json(world, entity));
  ecs::World scratch;
  const ecs::Entity copy = scratch.Create();
  ecs::LightComponent light = *world.TryGetConst<ecs::LightComponent>(entity);
  light.color = sun.color;
  light.intensity = sun.intensity;
  scratch.Add<ecs::LightComponent>(copy, light);
  MOSAIC_TRY_ASSIGN(JsonValue light_after, type->write_json(scratch, copy));

  std::vector<ComponentEdit> lights;
  lights.push_back({id, std::move(light_before), std::move(light_after)});
  return app.Query<UndoStack>()->Execute(
      std::make_unique<SetSun>(id, MakeSetPoses(ctx, {{id, before, after}}),
                               MakeSetComponentJson(ctx, "light", "sun", std::move(lights))));
}

void SealSceneSun(App &app) { app.Query<UndoStack>()->Seal(); }

} // namespace mosaic::editor
