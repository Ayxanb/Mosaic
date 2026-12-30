#pragma once

// Asynchronous priority-queued asset streaming loader with request
// deduplication, bounded queues, frame-budgeted main-thread completion polling,
// and debounced directory hot-reload notifications. Loads run as background
// jobs on mosaic::jobsystem; the loader owns no threads besides the development
// file watcher.

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/base/type_id.hpp>

namespace mosaic::assets {

/// Lower values are dispatched first; FIFO within a priority.
enum class LoadPriority : u8 {
  Critical = 0u,
  Normal = 1u,
  Background = 2u,
};

/// Ready and Failed are reported once the load has finished, which can be before PollCompletions
/// has delivered it.
enum class LoadStatus : u8 {
  Pending = 0u,
  Loading = 1u,
  Ready = 2u,
  Failed = 3u,
  Cancelled = 4u,
};

using AsyncRequestId = u64;
inline constexpr AsyncRequestId kInvalidAsyncRequest = 0u;

/// Counters are cumulative and count requests; in_flight counts queued or running loads and
/// ready_queue finished loads awaiting PollCompletions, both of which deduplicated requests share.
struct AsyncLoaderStats {
  u64 submitted = 0;
  u64 completed = 0;
  u64 failed = 0;
  u64 cancelled = 0;
  u32 in_flight = 0;
  u32 ready_queue = 0;
  /// Requests refused because max_outstanding was reached.
  u64 rejected = 0;
};

struct AsyncLoaderLimits {
  /// Requests that are neither delivered nor cancelled. Further requests return
  /// kInvalidAsyncRequest.
  u32 max_outstanding = 4096u;
  /// Finished payloads held for PollCompletions; loading pauses when reached.
  u32 max_ready = 256u;
};

/// Runs loader functions on mosaic::jobsystem background jobs and delivers results on whichever
/// thread calls PollCompletions, normally the main thread. Members are thread-safe. Loader
/// functions run on workers and must not throw; completion callbacks and reload listeners run
/// unlocked and may call back into the loader.
///
/// The loader keeps no assets: requests are only shared while their load is in flight. To keep
/// what was loaded, put it in an AssetCache from the completion callback. Do not acquire from a
/// cache in a loader function, since a cancelled request would never release it.
class MOSAIC_ASSETS_API AsyncAssetLoader {
public:
  using ErasedPayload = std::shared_ptr<void>;
  using ErasedLoaderFn = std::function<Result<ErasedPayload>(std::string_view)>;
  using ErasedCompleteFn = std::function<void(std::string_view, Result<ErasedPayload> &, bool)>;

  explicit AsyncAssetLoader(AsyncLoaderLimits limits = {});
  AsyncAssetLoader(const AsyncAssetLoader &) = delete;
  AsyncAssetLoader &operator=(const AsyncAssetLoader &) = delete;
  AsyncAssetLoader(AsyncAssetLoader &&) = delete;
  AsyncAssetLoader &operator=(AsyncAssetLoader &&) = delete;
  ~AsyncAssetLoader();

  /// Starts dispatching, at most `max_concurrency` loads at a time; requests made earlier are
  /// queued until then. A second call does nothing. Without job system workers, loads run inline on
  /// the submitting thread.
  void Initialize(u32 max_concurrency = 2u);

  /// Cancels every undelivered request, waits for running loads and stops directory watching.
  /// Idempotent. Requests are rejected until the next Initialize. Call before jobsystem::Shutdown
  /// and never from a loader function.
  void Shutdown();

  /// Queues a raw byte load. Returns kInvalidAsyncRequest for a null loader, after Shutdown, or
  /// when max_outstanding is reached. A request for a path that is already pending or loading with
  /// the same payload type joins it: its `loader_fn` is ignored, its callback is added and the
  /// higher priority wins.
  AsyncRequestId
  RequestBytes(std::string virtual_path,
               std::function<Result<std::vector<u8>>(std::string_view)> loader_fn,
               std::function<void(std::string_view, Result<std::vector<u8>>)> on_complete,
               LoadPriority priority = LoadPriority::Normal);

  /// RequestBytes for any payload type. Copyable types are deduplicated and each callback gets its
  /// own copy; move-only types are loaded once per request and moved into the callback.
  template <typename T>
  AsyncRequestId RequestTyped(std::string virtual_path,
                              std::function<Result<T>(std::string_view)> loader_fn,
                              std::function<void(std::string_view, Result<T>)> on_complete,
                              LoadPriority priority = LoadPriority::Normal) {
    if (!loader_fn) {
      return kInvalidAsyncRequest;
    }

    ErasedLoaderFn erased_loader =
        [fn = std::move(loader_fn)](std::string_view path) -> Result<ErasedPayload> {
      Result<T> loaded = fn(path);
      if (!loaded.has_value()) {
        return std::unexpected(std::move(loaded.error()));
      }
      return ErasedPayload(std::make_shared<T>(std::move(*loaded)));
    };

    ErasedCompleteFn erased_complete;
    if (on_complete) {
      erased_complete = [cb = std::move(on_complete)](std::string_view path,
                                                      Result<ErasedPayload> &res,
                                                      bool move_payload) mutable {
        if (!res.has_value()) {
          if (move_payload) {
            cb(path, std::unexpected(std::move(res.error())));
          } else {
            cb(path, std::unexpected(res.error()));
          }
          return;
        }
        if constexpr (std::is_copy_constructible_v<T>) {
          if (move_payload) {
            T *typed = static_cast<T *>(res.value().get());
            cb(path, Result<T>(std::move(*typed)));
          } else {
            const T *typed = static_cast<const T *>(res.value().get());
            cb(path, Result<T>(*typed));
          }
        } else {
          T *typed = static_cast<T *>(res.value().get());
          cb(path, Result<T>(std::move(*typed)));
        }
      };
    }

    return RequestErased(std::move(virtual_path), TypeIdOf<T>(), std::move(erased_loader),
                         std::move(erased_complete), priority, std::is_copy_constructible_v<T>);
  }

  /// True means the callback will not be invoked, also when called from another callback of the
  /// same PollCompletions. False if the request was already delivered, cancelled or unknown. A
  /// load already running is not interrupted.
  bool Cancel(AsyncRequestId id);

  /// Failed also for unknown ids, which includes finished requests older than the last 1024.
  [[nodiscard]] LoadStatus Status(AsyncRequestId id) const;

  /// Invokes the callbacks of up to `max_completions` finished loads and returns that number of
  /// loads, which can be fewer than the callbacks run.
  u32 PollCompletions(u32 max_completions = 64u);

  [[nodiscard]] AsyncLoaderStats Stats() const;

  /// Watches `dir` recursively, replacing any previous watch, and coalesces changes until a path
  /// has been quiet for `debounce_seconds`. Fails with InvalidArgument for a negative delay,
  /// FileNotFound if the directory cannot be watched and UnsupportedFormat in builds without
  /// MOSAIC_ENABLE_FILE_WATCHER.
  [[nodiscard]] VoidResult WatchDirectory(PathArg dir, f32 debounce_seconds = 0.15f);

  /// Also discards changes not yet dispatched.
  void StopWatching();

  /// Returns 0 for an empty function. The path is relative to the watched directory; "*" means too
  /// many paths changed to list, so rescan everything.
  u64 AddReloadListener(std::function<void(std::string_view relative_path)> listener);

  /// The listener is not called again, also by a PollHotReloads under way. A removal from another
  /// thread does not wait for a call already running.
  void RemoveReloadListener(u64 listener_id);

  /// Advances the debounce timers by `dt_seconds` and calls the listeners, on this thread, for each
  /// path now due, in sorted order. Returns the number of paths.
  u32 PollHotReloads(f32 dt_seconds);

  /// Test hook that feeds the debouncer without a filesystem event.
  void NotifyFileChangedForTest(std::string relative_path);

private:
  AsyncRequestId RequestErased(std::string virtual_path, TypeId type_tag, ErasedLoaderFn loader_fn,
                               ErasedCompleteFn on_complete, LoadPriority priority,
                               bool allow_dedup);

  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace mosaic::assets
