#pragma once

#include "core/ecs.hpp"
#include "core/types.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace helios {

class UndoStack {
public:
    static constexpr size_t kMaxLevels = 100;

    void clear();

    // Captures a full scene snapshot before a mutation. If coalesceKey matches
    // the top undo entry within a short interval, merges instead of flooding.
    void pushSnapshot(
        const std::string& label,
        const Registry& registry,
        const RenderSettings& settings,
        double nowSec = 0.0,
        bool allowCoalesce = false);

    // Explicit begin/commit edit pattern for interactive gizmo/slider drags.
    void beginEdit(const std::string& label, const Registry& registry, const RenderSettings& settings);
    void commitEdit(const Registry& registry, const RenderSettings& settings);
    void cancelEdit();

    bool canUndo() const { return !undoStack_.empty(); }
    bool canRedo() const { return !redoStack_.empty(); }
    size_t undoCount() const { return undoStack_.size(); }
    size_t redoCount() const { return redoStack_.size(); }

    std::string undoLabel() const { return undoStack_.empty() ? std::string{} : undoStack_.back().label; }
    std::string redoLabel() const { return redoStack_.empty() ? std::string{} : redoStack_.back().label; }

    bool undo(Registry& registry, RenderSettings& settings);
    bool redo(Registry& registry, RenderSettings& settings);

private:
    struct Entry {
        std::string label{};
        std::string json{};
        double timestampSec = -100.0;
    };

    std::vector<Entry> undoStack_{};
    std::vector<Entry> redoStack_{};
    bool editing_ = false;
    std::string pendingLabel_{};
    std::string pendingBeforeJson_{};
};

} // namespace helios
