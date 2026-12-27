#include <mosaic/core/profiler.hpp>

#include <cstddef>
#include <type_traits>
#include <tracy/TracyC.h>

namespace mosaic::core::profiling {

static_assert(std::is_standard_layout_v<SourceLocationData> &&
                  std::is_trivially_copyable_v<SourceLocationData>,
              "SourceLocationData must be a standard-layout POD type");
static_assert(sizeof(SourceLocationData) == sizeof(___tracy_source_location_data),
              "SourceLocationData size mismatch with ___tracy_source_location_data");
static_assert(alignof(SourceLocationData) == alignof(___tracy_source_location_data),
              "SourceLocationData alignment mismatch with ___tracy_source_location_data");
static_assert(offsetof(SourceLocationData, name) == offsetof(___tracy_source_location_data, name),
              "SourceLocationData::name offset mismatch");
static_assert(offsetof(SourceLocationData, function) ==
                  offsetof(___tracy_source_location_data, function),
              "SourceLocationData::function offset mismatch");
static_assert(offsetof(SourceLocationData, file) == offsetof(___tracy_source_location_data, file),
              "SourceLocationData::file offset mismatch");
static_assert(offsetof(SourceLocationData, line) == offsetof(___tracy_source_location_data, line),
              "SourceLocationData::line offset mismatch");
static_assert(offsetof(SourceLocationData, color) == offsetof(___tracy_source_location_data, color),
              "SourceLocationData::color offset mismatch");

Zone::Zone(const SourceLocationData *srcloc) noexcept {
  if (!TracyCIsConnected || srcloc == nullptr)
    return;
  const auto *tracy_srcloc = reinterpret_cast<const ___tracy_source_location_data *>(srcloc);
  const auto context = ___tracy_emit_zone_begin(tracy_srcloc, 1);
  id_ = context.id;
  active_ = context.active;
}

Zone::~Zone() {
  if (active_)
    ___tracy_emit_zone_end({id_, active_});
}

void Frame() noexcept { TracyCFrameMark; }

void Plot(const char *name, f64 value) noexcept { TracyCPlot(name, value); }

void Message(const char *text, size_t length) noexcept { TracyCMessage(text, length); }

} /* namespace mosaic::core::profiling */
