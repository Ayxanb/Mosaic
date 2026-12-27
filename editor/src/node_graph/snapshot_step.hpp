#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <utility>

#include "modules/editor_core/undo_stack.hpp"

namespace mosaic::editor {

/// A step of a document that keeps what was there before and after it, and `show`s either.
template <typename State> class SnapshotStep final : public EditCommand {
public:
  SnapshotStep(std::string label, State before, State after,
               std::function<void(const State &)> show, u64 key)
      : label_(std::move(label)), before_(std::move(before)), after_(std::move(after)),
        show_(std::move(show)), key_(key) {}

  [[nodiscard]] std::string_view Label() const noexcept override { return label_; }
  [[nodiscard]] VoidResult Apply() override {
    show_(after_);
    return {};
  }
  [[nodiscard]] VoidResult Revert() override {
    show_(before_);
    return {};
  }
  [[nodiscard]] u64 MergeKey() const noexcept override { return key_; }
  [[nodiscard]] bool MergeWith(const EditCommand &next) override {
    after_ = static_cast<const SnapshotStep &>(next).after_;
    return true;
  }

private:
  std::string label_;
  State before_;
  State after_;
  std::function<void(const State &)> show_;
  u64 key_;
};

} // namespace mosaic::editor
