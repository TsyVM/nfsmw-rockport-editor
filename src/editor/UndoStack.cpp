#include "editor/UndoStack.h"
#include "core/Logger.h"

namespace nfsmw {

bool TransformCommand::MergeWith(const ICommand& next) {
    const auto* tc = dynamic_cast<const TransformCommand*>(&next);
    if (!tc || tc->entries_.size() != entries_.size()) return false;
    for (size_t i = 0; i < entries_.size(); ++i)
        if (entries_[i].id != tc->entries_[i].id) return false;
    // Same entity set: keep our `before`, take their `after`.
    for (size_t i = 0; i < entries_.size(); ++i)
        entries_[i].after = tc->entries_[i].after;
    return true;
}

void UndoStack::Push(std::unique_ptr<ICommand> cmd, bool execute) {
    if (!cmd) return;
    if (execute) cmd->Do(scene_);

    // Drop the redo tail.
    stack_.resize(cursor_);

    // Try merging into the previous command (continuous gizmo drags).
    if (!stack_.empty() && stack_.back()->MergeWith(*cmd)) {
        return;
    }

    stack_.push_back(std::move(cmd));
    if (stack_.size() > limit_) {
        // O(1) with std::deque — was O(n) with std::vector::erase(begin()).
        stack_.pop_front();
    }
    cursor_ = stack_.size();
}

void UndoStack::Undo() {
    if (!CanUndo()) return;
    --cursor_;
    stack_[cursor_]->Undo(scene_);
    LOG_DEBUG("Undo: {}", stack_[cursor_]->Name());
}

void UndoStack::Redo() {
    if (!CanRedo()) return;
    stack_[cursor_]->Do(scene_);
    LOG_DEBUG("Redo: {}", stack_[cursor_]->Name());
    ++cursor_;
}

} // namespace nfsmw
