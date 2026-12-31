#include <mosaic/ecs/profiling.hpp>

#include <cerrno>
#include <cstdlib>
#include <cstring>

namespace mosaic::ecs {
namespace detail {

namespace {
/* Read once at module load: the profiling gate is fixed for the process. */
const bool g_profile_systems_enabled = std::getenv("MOSAIC_PROFILE_SYSTEMS") != nullptr;

/* Set by SystemScheduler around a system's Execute on the thread that runs the
   node; read by that same thread's ForEachParallel calls to append chunk time.
 */
thread_local f64 *t_node_parallel_accum = nullptr;

/* The positive number in environment variable `name`, or the default entity count. */
u64 EntityCountFromEnv(const char *name) noexcept {
  return ParsePositiveU64(std::getenv(name), 4096);
}

} /* namespace */

u64 ParsePositiveU64(const char *value, u64 fallback) noexcept {
  if (!value)
    return fallback;
  while (*value == ' ' || *value == '\t')
    ++value;
  if (*value == '\0' || *value == '-' || *value == '+')
    return fallback;
  errno = 0;
  char *end = nullptr;
  const unsigned long long parsed = std::strtoull(value, &end, 10);
  if (errno == ERANGE || end == value || *end != '\0' || parsed == 0ull)
    return fallback;
  return static_cast<u64>(parsed);
}

u32 ClampQueryChunkEntities(u64 value) noexcept {
  constexpr u64 kMaxChunk = static_cast<u64>(U32_MAX / 2u);
  if (value == 0u)
    return 1u;
  return static_cast<u32>(value > kMaxChunk ? kMaxChunk : value);
}

bool SystemProfilingEnabled() noexcept { return g_profile_systems_enabled; }

f64 *CurrentNodeParallelAccum() noexcept { return t_node_parallel_accum; }
void SetCurrentNodeParallelAccum(f64 *accum) noexcept { t_node_parallel_accum = accum; }

u64 ParallelQueryMinEntities() noexcept {
  static const u64 v = EntityCountFromEnv("MOSAIC_QUERY_PARALLEL_MIN");
  return v;
}
u32 ParallelQueryChunkEntities() noexcept {
  static const u32 v = ClampQueryChunkEntities(EntityCountFromEnv("MOSAIC_QUERY_CHUNK_ENTITIES"));
  return v;
}

} /* namespace detail */
} /* namespace mosaic::ecs */
