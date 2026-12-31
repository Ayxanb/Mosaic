#include "modules/editor_core/notifications.hpp"

#include <algorithm>
#include <utility>

#include <mosaic/app/app.hpp>

namespace mosaic::editor {

void Notifications::RemoveIf(auto condition) {
  for (Notice &notice : notices_) {
    if (condition(notice)) {
      leaving_.push_back(notice);
      leaving_.back().age_seconds = 0.0f;
    }
  }
  std::erase_if(notices_, condition);
}

void Notifications::Post(std::string key, NoticeLevel level, std::string title,
                         std::string detail) {
  // The new one takes the place of the old one at once.
  const auto same = [&key](const Notice &notice) { return notice.key == key; };
  std::erase_if(notices_, same);
  std::erase_if(leaving_, same);
  notices_.push_back({.key = std::move(key),
                      .level = level,
                      .title = std::move(title),
                      .detail = std::move(detail)});
}

void Notifications::Dismiss(std::string_view key) {
  RemoveIf([key](const Notice &notice) { return notice.key == key; });
}

void Notifications::Update(f32 delta_seconds) {
  for (std::vector<Notice> *notices : {&notices_, &leaving_}) {
    for (Notice &notice : *notices)
      notice.age_seconds += std::max(delta_seconds, 0.0f);
  }
  std::erase_if(leaving_, [](const Notice &notice) { return notice.age_seconds >= kLeaveSeconds; });
  RemoveIf([](const Notice &notice) {
    return notice.level != NoticeLevel::Error && notice.age_seconds >= kLifetimeSeconds;
  });
}

void PostNotice(App &app, std::string key, NoticeLevel level, std::string title,
                std::string detail) {
  if (auto *notices = app.Query<Notifications>()) {
    notices->Post(std::move(key), level, std::move(title), std::move(detail));
  }
}

} // namespace mosaic::editor
