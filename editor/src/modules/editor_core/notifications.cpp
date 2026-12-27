#include "modules/editor_core/notifications.hpp"

#include <algorithm>
#include <utility>

namespace mosaic::editor {

void Notifications::Post(std::string key, NoticeLevel level, std::string title,
                         std::string detail) {
  Dismiss(key);
  notices_.push_back({.key = std::move(key),
                      .level = level,
                      .title = std::move(title),
                      .detail = std::move(detail)});
}

void Notifications::Dismiss(std::string_view key) noexcept {
  std::erase_if(notices_, [key](const Notice &notice) { return notice.key == key; });
}

void Notifications::Update(f32 delta_seconds) noexcept {
  for (Notice &notice : notices_)
    notice.age_seconds += std::max(delta_seconds, 0.0f);
  std::erase_if(notices_, [](const Notice &notice) {
    return notice.level != NoticeLevel::Error && notice.age_seconds >= kLifetimeSeconds;
  });
}

} // namespace mosaic::editor
