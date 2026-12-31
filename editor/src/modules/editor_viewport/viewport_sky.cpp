#include "modules/editor_viewport/viewport.hpp"

#include <utility>

#include <mosaic/app/app.hpp>
#include <mosaic/base/logging.hpp>
#include <mosaic/gfx/staging_uploader.hpp>

#include "host/editor_services.hpp"

namespace mosaic::editor {

MOSAIC_LOG_CATEGORY(LogViewportSky, "ViewportSky", ::mosaic::logging::Priority::Info);

namespace {

// Building the maps takes a moment, so it waits for a slider that is being dragged to rest.
constexpr f32 kSettleSeconds = 0.15f;

[[nodiscard]] bool Same(const gfx::ProceduralSkyIblDesc &a,
                        const gfx::ProceduralSkyIblDesc &b) noexcept {
  return a.sun_dir == b.sun_dir && a.sun_color == b.sun_color && a.sky_zenith == b.sky_zenith &&
         a.sky_horizon == b.sky_horizon && a.ground_color == b.ground_color;
}

[[nodiscard]] Result<gfx::ProceduralIblResources> BuildSky(rhi::RhiDevice &device,
                                                           const gfx::ProceduralSkyIblDesc &desc) {
  MOSAIC_TRY_ASSIGN(gfx::StagingUploader uploader, gfx::StagingUploader::Create(device));
  MOSAIC_TRY_ASSIGN(rhi::CommandEncoder encoder, device.BeginCommands(rhi::QueueType::Graphics));
  MOSAIC_TRY_ASSIGN(gfx::ProceduralIblResources sky,
                    gfx::GenerateProceduralSkyIbl(device, uploader, encoder, desc));
  const auto finish = [&]() -> VoidResult {
    MOSAIC_TRY_ASSIGN(const rhi::TimelinePoint uploaded,
                      uploader.Submit(device, std::move(encoder)));
    if (const Result<bool> waited = device.Wait(uploaded); !waited) {
      return std::unexpected(waited.error());
    }
    return {};
  };
  if (const VoidResult finished = finish(); !finished) {
    gfx::DestroyProceduralIbl(device, sky);
    return std::unexpected(finished.error());
  }
  return sky;
}

} // namespace

const ViewSettings *Viewport::Settings() const { return app_.Query<ViewSettings>(); }

void Viewport::UpdateSky(f32 delta_seconds) {
  const ViewSettings *const settings = Settings();
  if (settings == nullptr) {
    return;
  }
  const EnvironmentSettings &environment = settings->environment;
  gfx::ProceduralSkyIblDesc wanted{.sky_zenith = environment.zenith,
                                   .sky_horizon = environment.horizon,
                                   .ground_color = environment.ground};
  // Scenes lit only by lamps keep the sky of the default sun.
  if (sun_.intensity > 0.0f) {
    wanted.sun_dir = sun_.direction;
    wanted.sun_color = sun_.color;
  }
  if (!Same(wanted, sky_wanted_)) {
    sky_wanted_ = wanted;
    sky_stable_seconds_ = 0.0f;
    return;
  }
  sky_stable_seconds_ += delta_seconds;
  if (Same(sky_wanted_, sky_built_) || sky_stable_seconds_ < kSettleSeconds) {
    return;
  }
  sky_built_ = sky_wanted_;
  Result<gfx::ProceduralIblResources> sky = BuildSky(graphics_.device, sky_built_);
  if (!sky) {
    MOSAIC_LOG_WARN(LogViewportSky, "The sky light was not updated: {}", sky.error().message);
    return;
  }
  gfx::DestroyProceduralIbl(graphics_.device, sky_light_);
  sky_light_ = std::move(*sky);
}

} // namespace mosaic::editor
