#pragma once
#include "Common.h"
#include <vector>
#include <functional>
#include <algorithm>

namespace nfsmw {

/// Tracks the set of selected entities. The last selected id is "primary"
/// (shown in the properties panel, used as the gizmo pivot).
class SelectionManager {
public:
    void Select(ObjectID id, bool additive = false) {
        if (!additive) selection_.clear();
        if (id != kInvalidID && !IsSelected(id))
            selection_.push_back(id);
        Notify();
    }

    void Toggle(ObjectID id) {
        if (id == kInvalidID) return;
        auto it = std::find(selection_.begin(), selection_.end(), id);
        if (it != selection_.end()) selection_.erase(it);
        else selection_.push_back(id);
        Notify();
    }

    void Deselect(ObjectID id) {
        std::erase(selection_, id);
        Notify();
    }

    void Clear() {
        if (selection_.empty()) return;
        selection_.clear();
        Notify();
    }

    bool IsSelected(ObjectID id) const {
        return std::find(selection_.begin(), selection_.end(), id) != selection_.end();
    }

    ObjectID Primary() const {
        return selection_.empty() ? kInvalidID : selection_.back();
    }

    const std::vector<ObjectID>& All() const { return selection_; }
    size_t Count() const { return selection_.size(); }
    bool   Empty() const { return selection_.empty(); }

    /// Fired whenever the selection set changes.
    std::function<void()> OnChanged;

private:
    void Notify() { if (OnChanged) OnChanged(); }
    std::vector<ObjectID> selection_;
};

} // namespace nfsmw
