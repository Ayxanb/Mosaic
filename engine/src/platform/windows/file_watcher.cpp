#include "win_internal.hpp"
#include "platform_log.hpp"
#include <mosaic/platform/file_watcher.hpp>

#if MOSAIC_WINDOWS_TU

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <filesystem>
#include <mutex>
#include <stop_token>
#include <thread>

namespace mosaic::platform {

class Win32FileWatcher final : public FileWatcher {
public:
  ~Win32FileWatcher() override { Stop(); }

  bool Start(const std::filesystem::path &directory, FileChangedFn callback, bool recursive) {
    callback_ = std::move(callback);
    recursive_ = recursive;
    buffer_.resize(64u * 1024u);
    directory_ =
        CreateFileW(directory.c_str(), FILE_LIST_DIRECTORY,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
    if (directory_ == INVALID_HANDLE_VALUE) {
      LOG_WARN(logcat::LogPlatform,
               "Watching directory '{}' failed: {}; changes will not be detected",
               PathArg(directory).Utf8(), Win32ErrorText(GetLastError()));
      return false;
    }
    overlapped_.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE ready_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stop_event_ || !overlapped_.hEvent || !ready_event) {
      if (ready_event)
        CloseHandle(ready_event);
      Stop();
      return false;
    }
    /* Arm overlapped I/O on the watcher thread so exiting the caller thread cannot cancel it,
       and block until armed so the first change after Create() cannot be lost. */
    std::atomic<bool> armed{false};
    thread_ = std::jthread([this, ready_event, &armed](std::stop_token stop) {
      worker_id_.store(std::this_thread::get_id());
      const bool ok = Arm();
      armed.store(ok, std::memory_order_release);
      SetEvent(ready_event);
      if (ok)
        WatchLoop(stop);
      worker_id_.store({});
    });
    WaitForSingleObject(ready_event, INFINITE);
    CloseHandle(ready_event);
    if (!armed.load(std::memory_order_acquire)) {
      Stop();
      return false;
    }
    return true;
  }

  void Stop() noexcept override {
    if (worker_id_.load() == std::this_thread::get_id()) {
      SetEvent(stop_event_);
      return;
    }
    std::scoped_lock lock(stop_mutex_);
    thread_.request_stop();
    if (stop_event_)
      SetEvent(stop_event_);
    if (thread_.joinable())
      thread_.join();
    if (pending_) {
      /* Cancellation may originate on a different thread than the armed
       * request. */

      CancelIoEx(directory_, &overlapped_);
      DWORD ignored = 0;
      GetOverlappedResult(directory_, &overlapped_, &ignored, TRUE);
      pending_ = false;
    }
    if (overlapped_.hEvent)
      CloseHandle(overlapped_.hEvent);
    overlapped_.hEvent = nullptr;
    if (stop_event_)
      CloseHandle(stop_event_);
    stop_event_ = nullptr;
    if (directory_ != INVALID_HANDLE_VALUE)
      CloseHandle(directory_);
    directory_ = INVALID_HANDLE_VALUE;
  }

private:
  bool Arm() {
    const HANDLE event = overlapped_.hEvent;
    overlapped_ = {};
    overlapped_.hEvent = event;
    ResetEvent(event);
    pending_ = ReadDirectoryChangesW(directory_, buffer_.data(), static_cast<DWORD>(buffer_.size()),
                                     recursive_ ? TRUE : FALSE,
                                     FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME,
                                     nullptr, &overlapped_, nullptr) != FALSE;
    if (!pending_)
      LOG_WARN(logcat::LogPlatform,
               "Arming directory change notifications failed: {}; watching stops",
               Win32ErrorText(GetLastError()));
    return pending_;
  }

  std::vector<std::string> Decode(DWORD bytes) const {
    /* Windows reports an empty batch when changes overflow the notification
     * buffer. */
    if (bytes == 0)
      return {"*"};
    constexpr size_t header = offsetof(FILE_NOTIFY_INFORMATION, FileName);
    std::vector<std::string> changed;
    size_t offset = 0;
    while (offset + header <= bytes) {
      const auto *info = reinterpret_cast<const FILE_NOTIFY_INFORMATION *>(buffer_.data() + offset);
      if (info->FileNameLength > bytes - offset - header ||
          info->FileNameLength % sizeof(WCHAR) != 0)
        return {"*"};
      if (info->Action == FILE_ACTION_MODIFIED || info->Action == FILE_ACTION_ADDED ||
          info->Action == FILE_ACTION_REMOVED || info->Action == FILE_ACTION_RENAMED_OLD_NAME ||
          info->Action == FILE_ACTION_RENAMED_NEW_NAME) {
        const int length = static_cast<int>(info->FileNameLength / sizeof(WCHAR));
        const int utf8_length =
            WideCharToMultiByte(CP_UTF8, 0, info->FileName, length, nullptr, 0, nullptr, nullptr);
        if (utf8_length > 0) {
          std::string name(static_cast<size_t>(utf8_length), '\0');
          WideCharToMultiByte(CP_UTF8, 0, info->FileName, length, name.data(), utf8_length, nullptr,
                              nullptr);
          if (std::find(changed.begin(), changed.end(), name) == changed.end())
            changed.push_back(std::move(name));
        }
      }
      if (info->NextEntryOffset == 0)
        break;
      if (info->NextEntryOffset < header || info->NextEntryOffset > bytes - offset)
        return {"*"};
      offset += info->NextEntryOffset;
    }
    return changed;
  }

  void WatchLoop(std::stop_token stop) {
    while (!stop.stop_requested()) {
      const HANDLE handles[]{stop_event_, overlapped_.hEvent};
      const DWORD wait = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
      if (wait == WAIT_OBJECT_0 || stop.stop_requested())
        return;
      if (wait != WAIT_OBJECT_0 + 1) {
        LOG_WARN(logcat::LogPlatform, "Waiting for directory changes failed: {}; watching stops",
                 Win32ErrorText(GetLastError()));
        return;
      }
      DWORD bytes = 0;
      if (!GetOverlappedResult(directory_, &overlapped_, &bytes, FALSE)) {
        pending_ = false;
        LOG_WARN(logcat::LogPlatform, "Reading directory changes failed: {}; watching stops",
                 Win32ErrorText(GetLastError()));
        return;
      }
      pending_ = false;
      auto changed = Decode(bytes);
      if (!Arm())
        return;
      if (!changed.empty() && callback_)
        callback_(std::move(changed));
    }
  }

  HANDLE directory_ = INVALID_HANDLE_VALUE;
  HANDLE stop_event_ = nullptr;
  OVERLAPPED overlapped_{};
  FileChangedFn callback_;
  std::vector<u8> buffer_;
  bool recursive_ = false;
  bool pending_ = false;
  std::mutex stop_mutex_;
  std::atomic<std::thread::id> worker_id_{};
  std::jthread thread_;
};

std::unique_ptr<FileWatcher> FileWatcher::Create(PathArg directory, FileChangedFn callback,
                                                 bool recursive) {
  auto watcher = std::make_unique<Win32FileWatcher>();
  if (!watcher->Start(PathFromUtf8<std::filesystem::path>(directory.Utf8()), std::move(callback),
                      recursive))
    return nullptr;
  return watcher;
}

} /* namespace mosaic::platform */
#endif
