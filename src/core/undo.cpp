#include "core/undo.hpp"
#include "core/log.hpp"
#include "core/scene.hpp"

namespace helios {

void UndoStack::clear() {
    undoStack_.clear();
    redoStack_.clear();
    editing_ = false;
    pendingLabel_.clear();
    pendingBeforeJson_.clear();
}

void UndoStack::pushSnapshot(
    const std::string& label,
    const Registry& registry,
    const RenderSettings& settings,
    double nowSec,
    bool allowCoalesce) {
    if (allowCoalesce && !undoStack_.empty()) {
        auto& top = undoStack_.back();
        if (top.label == label && (nowSec - top.timestampSec) < 0.75) {
            top.timestampSec = nowSec;
            redoStack_.clear();
            return;
        }
    }

    Entry entry;
    entry.label = label.empty() ? "Edit" : label;
    entry.json = SceneSerializer::serializeToString(registry, settings);
    entry.timestampSec = nowSec;

    if (undoStack_.size() >= kMaxLevels) {
        undoStack_.erase(undoStack_.begin());
    }
    undoStack_.push_back(std::move(entry));
    redoStack_.clear();
}

void UndoStack::beginEdit(const std::string& label, const Registry& registry, const RenderSettings& settings) {
    if (editing_) return;
    editing_ = true;
    pendingLabel_ = label.empty() ? "Edit" : label;
    pendingBeforeJson_ = SceneSerializer::serializeToString(registry, settings);
}

void UndoStack::commitEdit(const Registry& registry, const RenderSettings& settings) {
    if (!editing_) return;
    editing_ = false;
    const std::string afterJson = SceneSerializer::serializeToString(registry, settings);
    if (afterJson != pendingBeforeJson_) {
        Entry entry;
        entry.label = std::move(pendingLabel_);
        entry.json = std::move(pendingBeforeJson_);
        if (undoStack_.size() >= kMaxLevels) {
            undoStack_.erase(undoStack_.begin());
        }
        undoStack_.push_back(std::move(entry));
        redoStack_.clear();
    }
    pendingLabel_.clear();
    pendingBeforeJson_.clear();
}

void UndoStack::cancelEdit() {
    editing_ = false;
    pendingLabel_.clear();
    pendingBeforeJson_.clear();
}

bool UndoStack::undo(Registry& registry, RenderSettings& settings) {
    if (undoStack_.empty()) return false;
    Entry redoEntry;
    redoEntry.label = undoStack_.back().label;
    redoEntry.json = SceneSerializer::serializeToString(registry, settings);

    Entry restore = std::move(undoStack_.back());
    undoStack_.pop_back();

    if (!SceneSerializer::deserializeFromString(restore.json, registry, settings)) {
        HELIOS_ERROR("Undo", "Failed to restore snapshot '{}'", restore.label);
        return false;
    }

    if (redoStack_.size() >= kMaxLevels) {
        redoStack_.erase(redoStack_.begin());
    }
    redoStack_.push_back(std::move(redoEntry));
    HELIOS_INFO("Undo", "Undid '{}' ({} undo / {} redo left)", restore.label, undoStack_.size(), redoStack_.size());
    return true;
}

bool UndoStack::redo(Registry& registry, RenderSettings& settings) {
    if (redoStack_.empty()) return false;
    Entry undoEntry;
    undoEntry.label = redoStack_.back().label;
    undoEntry.json = SceneSerializer::serializeToString(registry, settings);

    Entry restore = std::move(redoStack_.back());
    redoStack_.pop_back();

    if (!SceneSerializer::deserializeFromString(restore.json, registry, settings)) {
        HELIOS_ERROR("Undo", "Failed to redo snapshot '{}'", restore.label);
        return false;
    }

    if (undoStack_.size() >= kMaxLevels) {
        undoStack_.erase(undoStack_.begin());
    }
    undoStack_.push_back(std::move(undoEntry));
    HELIOS_INFO("Undo", "Redid '{}' ({} undo / {} redo left)", restore.label, undoStack_.size(), redoStack_.size());
    return true;
}

} // namespace helios
