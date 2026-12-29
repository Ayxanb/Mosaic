#include "modules/editor_core/undo_stack.hpp"

#include <utility>

namespace mosaic::editor {

namespace {

[[nodiscard]] Error Nothing(const char *what) {
  return Error{ErrorCategory::InvalidArgument, what};
}

class Group final : public EditCommand {
public:
  Group(std::string label, std::vector<std::unique_ptr<EditCommand>> steps)
      : label_(std::move(label)), steps_(std::move(steps)) {}

  std::string_view Label() const noexcept override { return label_; }

  VoidResult Apply() override {
    for (size_t i = 0u; i < steps_.size(); ++i) {
      if (auto applied = steps_[i]->Apply(); !applied) {
        while (i > 0u) {
          // The world is as this step left it, so there is no cause to fail.
          (void)steps_[--i]->Revert();
        }
        return applied;
      }
    }
    return {};
  }

  VoidResult Revert() override {
    for (size_t i = steps_.size(); i > 0u; --i) {
      if (auto reverted = steps_[i - 1u]->Revert(); !reverted) {
        for (; i < steps_.size(); ++i) {
          (void)steps_[i]->Apply();
        }
        return reverted;
      }
    }
    return {};
  }

private:
  std::string label_;
  std::vector<std::unique_ptr<EditCommand>> steps_;
};

} // namespace

std::unique_ptr<EditCommand> MakeGroup(std::string label,
                                       std::vector<std::unique_ptr<EditCommand>> steps) {
  return std::make_unique<Group>(std::move(label), std::move(steps));
}

VoidResult UndoStack::Execute(std::unique_ptr<EditCommand> command) {
  if (!command) {
    return std::unexpected(Nothing("no command to execute"));
  }
  MOSAIC_TRY(command->Apply());
  Push(std::move(command));
  return {};
}

void UndoStack::Record(std::unique_ptr<EditCommand> command) {
  if (command) {
    Push(std::move(command));
  }
}

void UndoStack::Push(std::unique_ptr<EditCommand> command) {
  if (saved_at_ != kNoSavePoint && saved_at_ > position_) {
    saved_at_ = kNoSavePoint;
  }
  commands_.resize(position_);

  // Undo, Redo and MarkSaved seal, so a merge never changes what the save point refers to.
  if (!sealed_ && position_ > 0u) {
    EditCommand &top = *commands_.back();
    if (command->MergeKey() != 0u && command->MergeKey() == top.MergeKey() &&
        top.MergeWith(*command)) {
      ++merges_;
      return;
    }
  }

  commands_.push_back(std::move(command));
  ++position_;
  ++revision_;
  sealed_ = false;
  if (commands_.size() > limit_) {
    commands_.erase(commands_.begin());
    --position_;
    if (saved_at_ != kNoSavePoint) {
      saved_at_ = saved_at_ == 0u ? kNoSavePoint : saved_at_ - 1u;
    }
  }
}

void UndoStack::Seal() noexcept { sealed_ = true; }

VoidResult UndoStack::Undo() {
  if (!CanUndo()) {
    return std::unexpected(Nothing("nothing to undo"));
  }
  MOSAIC_TRY(commands_[position_ - 1u]->Revert());
  --position_;
  ++revision_;
  sealed_ = true;
  return {};
}

VoidResult UndoStack::Redo() {
  if (!CanRedo()) {
    return std::unexpected(Nothing("nothing to redo"));
  }
  MOSAIC_TRY(commands_[position_]->Apply());
  ++position_;
  ++revision_;
  sealed_ = true;
  return {};
}

std::string_view UndoStack::UndoLabel() const noexcept {
  return CanUndo() ? commands_[position_ - 1u]->Label() : std::string_view{};
}

std::string_view UndoStack::RedoLabel() const noexcept {
  return CanRedo() ? commands_[position_]->Label() : std::string_view{};
}

bool UndoStack::IsDirty() const noexcept {
  return aside_ ? aside_->position != aside_->saved_at : position_ != saved_at_;
}

void UndoStack::MarkSaved() noexcept {
  saved_at_ = position_;
  sealed_ = true;
}

void UndoStack::SetAside() {
  if (aside_) {
    return;
  }
  aside_ = History{std::move(commands_), position_, saved_at_};
  commands_.clear();
  position_ = 0u;
  saved_at_ = 0u;
  ++revision_;
  sealed_ = true;
}

void UndoStack::PutBack() noexcept {
  if (!aside_) {
    return;
  }
  commands_ = std::move(aside_->commands);
  position_ = aside_->position;
  saved_at_ = aside_->saved_at;
  aside_.reset();
  ++revision_;
  sealed_ = true;
}

void UndoStack::Clear() noexcept {
  aside_.reset();
  commands_.clear();
  position_ = 0u;
  saved_at_ = 0u;
  ++revision_;
  sealed_ = true;
}

} // namespace mosaic::editor
