#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>

namespace mosaic {
class App;
}

namespace mosaic::editor {

enum class NoticeLevel : u8 { Info, Success, Warning, Error };

struct Notice {
  std::string key{}; ///< A new notice replaces the one with the same key.
  NoticeLevel level = NoticeLevel::Info;
  std::string title{};
  std::string detail{}; ///< May have several lines, such as a compiler message.
  f32 age_seconds = 0.0f;
};

/// Messages that the shell shows in a corner without taking the focus. Errors stay until they are
/// dismissed or replaced; the others disappear by themselves. Main thread only.
class Notifications {
public:
  static constexpr f32 kLifetimeSeconds = 5.0f;
  static constexpr f32 kLeaveSeconds = 0.18f;

  void Post(std::string key, NoticeLevel level, std::string title, std::string detail = {});
  /// Takes a notice back, for example once the problem is fixed.
  void Dismiss(std::string_view key);
  void Update(f32 delta_seconds);
  /// Oldest first.
  [[nodiscard]] std::span<const Notice> Active() const noexcept { return notices_; }
  /// Those that went a moment ago, for a view that lets them fade. Their age counts from then, up
  /// to kLeaveSeconds.
  [[nodiscard]] std::span<const Notice> Leaving() const noexcept { return leaving_; }

private:
  void RemoveIf(auto condition);

  std::vector<Notice> notices_{};
  std::vector<Notice> leaving_{};
};

/// Posts to the Notifications of the App; without a shell there are none, and nothing happens.
void PostNotice(App &app, std::string key, NoticeLevel level, std::string title,
                std::string detail = {});

} // namespace mosaic::editor
