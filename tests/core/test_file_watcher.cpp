#include <doctest.h>

#include <mosaic/platform/file_watcher.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>
#include <vector>

using namespace mosaic;
namespace fs = std::filesystem;

/* GPU-free coverage for the OS-backed FileWatcher used by shader/asset
   hot-reload. Real background-thread + real filesystem, so these poll with a
   bounded timeout rather than asserting on exact callback timing. */

namespace {
fs::path TempDir() {
  static std::atomic<int> counter{0};
  fs::path dir = fs::temp_directory_path() / "gengine_file_watcher_test" /
                 std::to_string(counter.fetch_add(1));
  fs::create_directories(dir);
  return dir;
}

/* Poll `pred` for up to `timeout_ms`, sleeping briefly between checks. Returns
   true if `pred` became true before the timeout. */
template <typename Pred> bool WaitUntil(Pred &&pred, int timeout_ms = 3000) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (pred())
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return pred();
}
} /* namespace */

TEST_CASE("FileWatcher::Create rejects a directory that does not exist") {
  auto watcher = platform::FileWatcher::Create(TempDir() / "nope", [](std::vector<std::string>) {});
  CHECK(watcher == nullptr);
  if (watcher)
    watcher->Stop();
}

TEST_CASE("FileWatcher reports a file created in a flat (non-recursive) watch") {
  const fs::path dir = TempDir();

  std::mutex mutex;
  std::vector<std::string> changed;
  auto watcher = platform::FileWatcher::Create(
      dir,
      [&](std::vector<std::string> names) {
        std::lock_guard lock(mutex);
        changed.insert(changed.end(), names.begin(), names.end());
      },
      /*recursive=*/false);
  REQUIRE(watcher != nullptr);

  /* ReadDirectoryChangesW only captures changes issued after it's armed
     asynchronously, so give it a moment, then keep touching the file rather
     than racing one write. */
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  const bool saw_it = WaitUntil([&] {
    {
      std::ofstream f(dir / "created.txt", std::ios::app);
      f << "x";
    }
    std::lock_guard lock(mutex);
    return std::ranges::any_of(changed, [](const std::string &n) { return n == "created.txt"; });
  });
  CHECK(saw_it);

  watcher->Stop();
  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("FileWatcher::Stop is safe to call more than once and the destructor "
          "doesn't hang") {
  const fs::path dir = TempDir();
  auto watcher = platform::FileWatcher::Create(dir, [](std::vector<std::string>) {});
  REQUIRE(watcher != nullptr);
  watcher->Stop();
  watcher->Stop(); /* must not double-join / crash */
  watcher.reset(); /* destructor also calls Stop() - must not hang */
  CHECK(true);

  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("FileWatcher is armed before Create returns") {
  const fs::path dir = TempDir();
  std::atomic<bool> observed{false};
  auto watcher = platform::FileWatcher::Create(dir, [&](std::vector<std::string> names) {
    if (std::find(names.begin(), names.end(), "immediate.txt") != names.end())
      observed = true;
  });
  REQUIRE(watcher);
  {
    std::ofstream file(dir / "immediate.txt");
    file << "one change";
  }
  CHECK(WaitUntil([&] { return observed.load(); }));
  watcher->Stop();
  fs::remove_all(dir);
}

TEST_CASE("FileWatcher created on a short-lived thread survives and sees deletes") {
  const fs::path dir = TempDir();
  const fs::path target = dir / "ephemeral.txt";
  {
    std::ofstream file(target);
    file << "initial";
  }
  std::atomic<u32> events{0u};
  std::unique_ptr<platform::FileWatcher> watcher;
  std::thread creator([&] {
    watcher = platform::FileWatcher::Create(dir, [&](std::vector<std::string> names) {
      if (std::find(names.begin(), names.end(), "ephemeral.txt") != names.end())
        events.fetch_add(1u, std::memory_order_relaxed);
    });
  });
  creator.join();
  REQUIRE(watcher);

  {
    std::ofstream file(target, std::ios::trunc);
    file << "modified";
  }
  CHECK(WaitUntil([&] { return events.load() >= 1u; }));
  const u32 before_delete = events.load();
  std::error_code ec;
  REQUIRE(fs::remove(target, ec));
  CHECK(WaitUntil([&] { return events.load() > before_delete; }));

  watcher->Stop();
  fs::remove_all(dir, ec);
}

TEST_CASE("FileWatcher can be destroyed safely from inside its own callback") {
  const fs::path dir = TempDir();
  std::mutex guard;
  std::unique_ptr<platform::FileWatcher> watcher;
  std::atomic<bool> callback_ran{false};
  auto cleanup_done = std::make_shared<std::atomic<bool>>(false);

  struct SignalOnDestroy {
    std::shared_ptr<std::atomic<bool>> flag;
    SignalOnDestroy(std::shared_ptr<std::atomic<bool>> f) : flag(std::move(f)) {}
    SignalOnDestroy(SignalOnDestroy &&) noexcept = default;
    SignalOnDestroy &operator=(SignalOnDestroy &&) noexcept = default;
    SignalOnDestroy(const SignalOnDestroy &) = delete;
    SignalOnDestroy &operator=(const SignalOnDestroy &) = delete;
    ~SignalOnDestroy() {
      if (flag)
        flag->store(true, std::memory_order_release);
    }
  };

  {
    std::scoped_lock lock(guard);
    watcher = platform::FileWatcher::Create(
        dir, [&, done = SignalOnDestroy(cleanup_done)](std::vector<std::string>) {
          std::unique_ptr<platform::FileWatcher> doomed;
          {
            std::scoped_lock lk(guard);
            doomed = std::move(watcher);
          }
          doomed.reset();
          callback_ran.store(true, std::memory_order_release);
        });
    REQUIRE(watcher != nullptr);
  }

  {
    std::ofstream file(dir / "self_destroy.txt");
    file << "trigger";
  }

  CHECK(WaitUntil([&] { return callback_ran.load(std::memory_order_acquire); }));
  CHECK(WaitUntil([&] { return cleanup_done->load(std::memory_order_acquire); }));
  {
    std::scoped_lock lock(guard);
    CHECK(watcher == nullptr);
  }

  std::error_code ec;
  fs::remove_all(dir, ec);
}
