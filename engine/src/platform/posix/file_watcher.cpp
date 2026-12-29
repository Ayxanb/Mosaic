#include <mosaic/base/defines.hpp>
#include <mosaic/base/hash.hpp>
#if !defined(MOSAIC_PLATFORM_WINDOWS)

#include <mosaic/platform/file_watcher.hpp>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(__linux__)
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <unistd.h>
#else
#include <chrono>
#include <condition_variable>
#endif

namespace mosaic::platform {
namespace {

#if defined(__linux__)

constexpr uint32_t kInotifyWatchMask = IN_CLOSE_WRITE | IN_MODIFY | IN_MOVED_TO | IN_MOVED_FROM |
                                       IN_CREATE | IN_DELETE | IN_DELETE_SELF | IN_MOVE_SELF;

class InotifyState final : public std::enable_shared_from_this<InotifyState> {
public:
  InotifyState(std::filesystem::path dir, FileChangedFn callback, bool recursive)
      : dir_(std::move(dir)), callback_(std::move(callback)), recursive_(recursive) {}

  ~InotifyState() { CloseFds(); }

  bool Start() {
    inotify_fd_ = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (inotify_fd_ < 0) {
      return false;
    }

    stop_fd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (stop_fd_ < 0) {
      CloseFds();
      return false;
    }

    if (!AddWatchTree(dir_, {})) {
      CloseFds();
      return false;
    }

    /* Arm all watches before starting the worker thread so early changes are
     * never missed. Hold a shared_ptr on the worker so destroying FileWatcher
     * from inside the callback cannot free State while Run() is unwinding. */
    std::shared_ptr<InotifyState> self = shared_from_this();
    thread_ = std::thread([self = std::move(self)] {
      self->worker_id_.store(std::this_thread::get_id(), std::memory_order_release);
      self->Run();
      self->worker_id_.store({}, std::memory_order_release);
    });
    return true;
  }

  void Stop(bool destroying) {
    stopped_.store(true, std::memory_order_release);
    if (worker_id_.load(std::memory_order_acquire) == std::this_thread::get_id()) {
      if (destroying) {
        std::scoped_lock lock(stop_mutex_);
        if (thread_.joinable()) {
          thread_.detach();
        }
      }
      return;
    }
    std::scoped_lock lock(stop_mutex_);
    if (stop_fd_ >= 0) {
      const uint64_t wake_val = 1u;
      ssize_t rc = 0;
      do {
        rc = ::write(stop_fd_, &wake_val, sizeof(wake_val));
      } while (rc < 0 && errno == EINTR);
    }

    if (thread_.joinable()) {
      thread_.join();
    }
    CloseFds();
  }

private:
  void CloseFds() noexcept {
    if (inotify_fd_ >= 0) {
      (void)::close(inotify_fd_);
      inotify_fd_ = -1;
    }
    if (stop_fd_ >= 0) {
      (void)::close(stop_fd_);
      stop_fd_ = -1;
    }
  }

  bool AddSingleWatch(const std::filesystem::path &abs_dir, const std::filesystem::path &rel_dir) {
    const int wd = ::inotify_add_watch(inotify_fd_, abs_dir.c_str(), kInotifyWatchMask);
    if (wd < 0) {
      return false;
    }
    wd_to_rel_[wd] = rel_dir;
    return true;
  }

  bool AddWatchTree(const std::filesystem::path &root_abs, const std::filesystem::path &root_rel) {
    if (!AddSingleWatch(root_abs, root_rel)) {
      return false;
    }
    if (!recursive_) {
      return true;
    }

    std::error_code ec;
    constexpr auto options = std::filesystem::directory_options::skip_permission_denied;
    std::filesystem::recursive_directory_iterator it(root_abs, options, ec);
    const std::filesystem::recursive_directory_iterator end;
    for (; !ec && it != end; it.increment(ec)) {
      std::error_code st_ec;
      if (!it->is_directory(st_ec) || st_ec) {
        continue;
      }
      const auto rel = it->path().lexically_relative(dir_);
      if (!rel.empty()) {
        (void)AddSingleWatch(it->path(), rel);
      }
    }
    return true;
  }

  void Run() {
    alignas(struct inotify_event) char buf[16384];
    struct pollfd fds[2]{};
    fds[0].fd = inotify_fd_;
    fds[0].events = POLLIN;
    fds[1].fd = stop_fd_;
    fds[1].events = POLLIN;

    while (!stopped_.load(std::memory_order_acquire)) {
      fds[0].revents = 0;
      fds[1].revents = 0;
      const int ready = ::poll(fds, 2, -1);
      if (ready < 0) {
        if (errno == EINTR) {
          continue;
        }
        break;
      }

      if ((fds[1].revents & POLLIN) != 0 || stopped_.load(std::memory_order_acquire)) {
        break;
      }

      if ((fds[0].revents & POLLIN) == 0) {
        continue;
      }

      std::vector<std::string> changed;
      bool overflow = false;

      for (;;) {
        const ssize_t len = ::read(inotify_fd_, buf, sizeof(buf));
        if (len < 0) {
          if (errno == EINTR) {
            continue;
          }
          if (errno == EAGAIN || errno == EWOULDBLOCK) {
            break;
          }
          return;
        }
        if (len == 0) {
          break;
        }

        ssize_t offset = 0;
        while (offset + static_cast<ssize_t>(sizeof(struct inotify_event)) <= len) {
          struct inotify_event ev = {};
          std::memcpy(&ev, buf + offset, sizeof(ev));
          const ssize_t step =
              static_cast<ssize_t>(sizeof(struct inotify_event)) + static_cast<ssize_t>(ev.len);
          if (offset + step > len) {
            break;
          }

          if ((ev.mask & IN_Q_OVERFLOW) != 0u) {
            overflow = true;
            offset += step;
            continue;
          }

          if ((ev.mask & IN_IGNORED) != 0u) {
            wd_to_rel_.erase(ev.wd);
            offset += step;
            continue;
          }

          if (ev.len > 0u) {
            const char *name_ptr = buf + offset + sizeof(struct inotify_event);
            const std::size_t max_name_len = static_cast<std::size_t>(ev.len);
            const std::size_t name_len = ::strnlen(name_ptr, max_name_len);
            if (name_len > 0u) {
              const auto it = wd_to_rel_.find(ev.wd);
              if (it != wd_to_rel_.end()) {
                const std::filesystem::path name_path(name_ptr, name_ptr + name_len);
                const std::filesystem::path rel_path =
                    it->second.empty() ? name_path : (it->second / name_path);

                if ((ev.mask & IN_ISDIR) != 0u) {
                  if (recursive_ && (ev.mask & (IN_CREATE | IN_MOVED_TO)) != 0u) {
                    (void)AddWatchTree(dir_ / rel_path, rel_path);
                  }
                } else if ((ev.mask & (IN_CLOSE_WRITE | IN_MODIFY | IN_MOVED_TO | IN_MOVED_FROM |
                                       IN_CREATE | IN_DELETE)) != 0u) {
                  changed.push_back(rel_path.generic_string());
                }
              }
            }
          }

          offset += step;
        }
      }

      if (overflow) {
        changed.clear();
        changed.emplace_back("*");
      } else if (!changed.empty()) {
        std::ranges::sort(changed);
        changed.erase(std::unique(changed.begin(), changed.end()), changed.end());
      }

      if (!changed.empty() && callback_) {
        callback_(std::move(changed));
      }
    }
  }

  std::filesystem::path dir_;
  FileChangedFn callback_;
  bool recursive_ = false;
  int inotify_fd_ = -1;
  int stop_fd_ = -1;
  std::unordered_map<int, std::filesystem::path> wd_to_rel_;
  std::atomic<bool> stopped_{false};
  std::mutex stop_mutex_;
  std::atomic<std::thread::id> worker_id_{};
  std::thread thread_;
};

class InotifyFileWatcher final : public FileWatcher {
public:
  explicit InotifyFileWatcher(std::shared_ptr<InotifyState> state) : state_(std::move(state)) {}

  ~InotifyFileWatcher() override {
    if (state_)
      state_->Stop(true);
  }

  void Stop() override {
    if (state_)
      state_->Stop(false);
  }

private:
  std::shared_ptr<InotifyState> state_;
};

#else

class PollingState final : public std::enable_shared_from_this<PollingState> {
public:
  PollingState(std::filesystem::path dir, FileChangedFn callback, bool recursive)
      : dir_(std::move(dir)), callback_(std::move(callback)), recursive_(recursive) {}

  void Start() {
    Snapshot(timestamps_);
    std::shared_ptr<PollingState> self = shared_from_this();
    thread_ = std::thread([self = std::move(self)] {
      self->worker_id_.store(std::this_thread::get_id(), std::memory_order_release);
      self->Run();
      self->worker_id_.store({}, std::memory_order_release);
    });
  }

  void Stop(bool destroying) {
    {
      std::scoped_lock lock(wake_mutex_);
      stopped_.store(true, std::memory_order_release);
    }
    wake_.notify_all();
    if (worker_id_.load(std::memory_order_acquire) == std::this_thread::get_id()) {
      if (destroying) {
        std::scoped_lock lock(stop_mutex_);
        if (thread_.joinable())
          thread_.detach();
      }
      return;
    }
    std::scoped_lock lock(stop_mutex_);
    if (thread_.joinable())
      thread_.join();
  }

private:
  using StampMap = std::unordered_map<std::string, std::filesystem::file_time_type,
                                      base::TransparentStringHash, base::TransparentStringEqual>;

  void Snapshot(StampMap &out) const {
    out.clear();
    std::error_code ec;
    if (!std::filesystem::exists(dir_, ec))
      return;
    const auto record = [&](const std::filesystem::directory_entry &e) {
      std::error_code status;
      if (!e.is_regular_file(status))
        return;
      const auto rel = e.path().lexically_relative(dir_);
      const auto ts = e.last_write_time(status);
      if (!status && !rel.empty())
        out.emplace(rel.generic_string(), ts);
    };
    constexpr auto options = std::filesystem::directory_options::skip_permission_denied;
    const auto scan = [&](auto it) {
      const decltype(it) end;
      for (; !ec && it != end; it.increment(ec))
        record(*it);
    };
    if (recursive_) {
      scan(std::filesystem::recursive_directory_iterator(dir_, options, ec));
    } else {
      scan(std::filesystem::directory_iterator(dir_, options, ec));
    }
  }

  void Run() {
    StampMap current;
    while (!stopped_.load(std::memory_order_acquire)) {
      {
        std::unique_lock lock(wake_mutex_);
        wake_.wait_for(lock, std::chrono::milliseconds(200),
                       [&] { return stopped_.load(std::memory_order_acquire); });
      }
      if (stopped_.load(std::memory_order_acquire))
        break;
      Snapshot(current);
      std::vector<std::string> changed;
      for (const auto &[path, ts] : current) {
        auto it = timestamps_.find(path);
        if (it == timestamps_.end() || it->second != ts)
          changed.push_back(path);
      }
      for (const auto &[path, _] : timestamps_) {
        if (!current.contains(path))
          changed.push_back(path);
      }
      timestamps_.swap(current);
      if (!changed.empty() && callback_) {
        std::ranges::sort(changed);
        callback_(std::move(changed));
      }
    }
  }

  std::filesystem::path dir_;
  FileChangedFn callback_;
  bool recursive_ = false;
  StampMap timestamps_;
  std::atomic<bool> stopped_{false};
  std::mutex stop_mutex_;
  std::mutex wake_mutex_;
  std::condition_variable wake_;
  std::atomic<std::thread::id> worker_id_{};
  std::thread thread_;
};

class PollingFileWatcher final : public FileWatcher {
public:
  explicit PollingFileWatcher(std::shared_ptr<PollingState> state) : state_(std::move(state)) {}

  ~PollingFileWatcher() override {
    if (state_)
      state_->Stop(true);
  }

  void Stop() override {
    if (state_)
      state_->Stop(false);
  }

private:
  std::shared_ptr<PollingState> state_;
};

#endif

} /* namespace */

std::unique_ptr<FileWatcher> FileWatcher::Create(PathArg dir_arg, FileChangedFn callback,
                                                 bool recursive) {
  const auto dir = PathFromUtf8<std::filesystem::path>(dir_arg.Utf8());
  std::error_code ec;
  if (!std::filesystem::is_directory(dir, ec))
    return nullptr;
#if defined(__linux__)
  auto state = std::make_shared<InotifyState>(dir, std::move(callback), recursive);
  if (!state->Start()) {
    return nullptr;
  }
  return std::make_unique<InotifyFileWatcher>(std::move(state));
#else
  auto state = std::make_shared<PollingState>(dir, std::move(callback), recursive);
  state->Start();
  return std::make_unique<PollingFileWatcher>(std::move(state));
#endif
}

} /* namespace mosaic::platform */

#endif
