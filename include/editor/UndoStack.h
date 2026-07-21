#pragma once
#include "Common.h"
#include "editor/Scene.h"
#include <memory>
#include <deque>
#include <string>

namespace nfsmw {

/// Command interface for undoable operations.
class ICommand {
public:
    virtual ~ICommand() = default;
    virtual void Do(Scene& scene)   = 0;
    virtual void Undo(Scene& scene) = 0;
    virtual std::string Name() const = 0;
    /// Try to merge a follow-up command into this one (e.g. continuous drag).
    virtual bool MergeWith(const ICommand& /*next*/) { return false; }
};

/// Transform change for one or more entities.
class TransformCommand : public ICommand {
public:
    struct Entry {
        ObjectID  id;
        glm::mat4 before;
        glm::mat4 after;
    };

    TransformCommand(std::string name, std::vector<Entry> entries)
        : name_(std::move(name)), entries_(std::move(entries)) {}

    void Do(Scene& scene) override {
        for (const auto& e : entries_) scene.ApplyTransform(e.id, e.after);
    }
    void Undo(Scene& scene) override {
        for (const auto& e : entries_) scene.ApplyTransform(e.id, e.before);
    }
    std::string Name() const override { return name_; }

    bool MergeWith(const ICommand& next) override;

    const std::vector<Entry>& Entries() const { return entries_; }

private:
    std::string        name_;
    std::vector<Entry> entries_;
};

/// Deletion of a scenery instance (Do deletes, Undo restores the same slot).
class DeleteInstanceCommand : public ICommand {
public:
    DeleteInstanceCommand(ObjectID id, uint32_t section, size_t container,
                          size_t element, std::string name)
        : currentId_(id), section_(section), container_(container),
          element_(element), name_(std::move(name)) {}

    void Do(Scene& scene) override {
        scene.DeleteInstance(currentId_);
    }
    void Undo(Scene& scene) override {
        auto r = scene.RestoreInstance(section_, container_, element_);
        if (r) currentId_ = r.value;   // restored under a fresh entity id
    }
    std::string Name() const override { return "Delete " + name_; }

private:
    ObjectID    currentId_;
    uint32_t    section_;
    size_t      container_, element_;
    std::string name_;
};

/// Addition (duplicate / place) of a scenery instance. The add has already
/// happened when the command is pushed; Do() only re-applies on redo.
class AddInstanceCommand : public ICommand {
public:
    AddInstanceCommand(ObjectID id, uint32_t section, size_t container,
                       size_t element, std::string name)
        : currentId_(id), section_(section), container_(container),
          element_(element), name_(std::move(name)) {}

    void Do(Scene& scene) override {
        if (first_) { first_ = false; return; }   // initial add already applied
        auto r = scene.RestoreInstance(section_, container_, element_);
        if (r) currentId_ = r.value;
    }
    void Undo(Scene& scene) override {
        scene.DeleteInstance(currentId_);
    }
    std::string Name() const override { return "Add " + name_; }

private:
    ObjectID    currentId_;
    uint32_t    section_;
    size_t      container_, element_;
    std::string name_;
    bool        first_ = true;
};

/// Addition of a trigger zone. Like AddInstanceCommand, the add has already
/// happened when the command is pushed; Do() only re-applies on redo.
class AddRegionCommand : public ICommand {
public:
    AddRegionCommand(ObjectID id, size_t element, std::string name)
        : currentId_(id), element_(element), name_(std::move(name)) {}

    void Do(Scene& scene) override {
        if (first_) { first_ = false; return; }
        auto r = scene.RestoreRegion(element_);
        if (r) currentId_ = r.value;
    }
    void Undo(Scene& scene) override { scene.DeleteRegion(currentId_); }
    std::string Name() const override { return "Add " + name_; }

private:
    ObjectID    currentId_;
    size_t      element_;
    std::string name_;
    bool        first_ = true;
};

/// Deletion of a trigger zone (Do deletes, Undo restores the same slot).
class DeleteRegionCommand : public ICommand {
public:
    DeleteRegionCommand(ObjectID id, size_t element, std::string name)
        : currentId_(id), element_(element), name_(std::move(name)) {}

    void Do(Scene& scene) override { scene.DeleteRegion(currentId_); }
    void Undo(Scene& scene) override {
        auto r = scene.RestoreRegion(element_);
        if (r) currentId_ = r.value;
    }
    std::string Name() const override { return "Delete " + name_; }

private:
    ObjectID    currentId_;
    size_t      element_;
    std::string name_;
};

/// Deletion of a world-mesh geometry object. Pre-save it is fully undoable
/// (the object is kept in the SolidList, flagged deleted, until a save commits
/// and drops it). Undo after a save can fail (the object is gone from disk) —
/// the command reports it and the .bak backup is the recovery path.
class DeleteGeometryCommand : public ICommand {
public:
    DeleteGeometryCommand(ObjectID id, uint32_t section, size_t container,
                          size_t element, std::string name)
        : currentId_(id), section_(section), container_(container),
          element_(element), name_(std::move(name)) {}

    void Do(Scene& scene) override { scene.DeleteGeometryObject(currentId_); }
    void Undo(Scene& scene) override {
        auto r = scene.RestoreGeometryObject(section_, container_, element_);
        if (r) currentId_ = r.value;
    }
    std::string Name() const override { return "Delete " + name_; }

private:
    ObjectID    currentId_;
    uint32_t    section_;
    size_t      container_, element_;
    std::string name_;
};

/// Object-flag change for one or more entities (geometry flags / scenery
/// flagsA+flagsB).
class FlagsCommand : public ICommand {
public:
    struct Entry {
        ObjectID id;
        uint32_t beforeA, beforeB;
        uint32_t afterA,  afterB;
    };

    FlagsCommand(std::string name, std::vector<Entry> entries)
        : name_(std::move(name)), entries_(std::move(entries)) {}

    void Do(Scene& scene) override {
        for (const auto& e : entries_) scene.SetFlags(e.id, e.afterA, e.afterB);
    }
    void Undo(Scene& scene) override {
        for (const auto& e : entries_) scene.SetFlags(e.id, e.beforeA, e.beforeB);
    }
    std::string Name() const override { return name_; }

private:
    std::string        name_;
    std::vector<Entry> entries_;
};

/// Visibility toggle.
class VisibilityCommand : public ICommand {
public:
    VisibilityCommand(ObjectID id, bool visible) : id_(id), visible_(visible) {}
    void Do(Scene& scene) override   { scene.SetVisible(id_, visible_); }
    void Undo(Scene& scene) override { scene.SetVisible(id_, !visible_); }
    std::string Name() const override { return visible_ ? "Show" : "Hide"; }
private:
    ObjectID id_;
    bool     visible_;
};

// ─────────────────────────────────────────────────────────────────────────────
class UndoStack {
public:
    explicit UndoStack(Scene& scene, size_t limit = 256)
        : scene_(scene), limit_(limit) {}

    /// Execute and record a command.
    void Push(std::unique_ptr<ICommand> cmd, bool execute = true);

    bool CanUndo() const { return cursor_ > 0; }
    bool CanRedo() const { return cursor_ < stack_.size(); }

    void Undo();
    void Redo();
    void Clear() { stack_.clear(); cursor_ = 0; }

    std::string UndoName() const { return CanUndo() ? stack_[cursor_ - 1]->Name() : ""; }
    std::string RedoName() const { return CanRedo() ? stack_[cursor_]->Name() : ""; }
    size_t Size() const { return stack_.size(); }

private:
    Scene& scene_;
    size_t limit_;
    // std::deque instead of std::vector: pop_front() is O(1), so the
    // limit-enforcement in Push() no longer shifts every element (issue #3).
    std::deque<std::unique_ptr<ICommand>> stack_;
    size_t cursor_ = 0;   ///< number of commands currently applied
};

} // namespace nfsmw
