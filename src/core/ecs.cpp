#include "core/ecs.hpp"

#include <algorithm>
#include <stack>

namespace helios {
namespace {

const std::vector<EntityId>& emptyChildren() {
    static const std::vector<EntityId> kEmpty;
    return kEmpty;
}

} // namespace

void Registry::ensureAliveSlot(EntityId id) {
    if (id >= alive_.size()) {
        alive_.resize(static_cast<size_t>(id) + 1, 0);
        entityDenseIndex_.resize(static_cast<size_t>(id) + 1, 0);
    }
}

EntityId Registry::createEntity(const std::string& name) {
    const EntityId id = nextId_++;
    ensureAliveSlot(id);
    alive_[id] = 1;
    entityDenseIndex_[id] = static_cast<uint32_t>(entities_.size());
    entities_.push_back(id);

    add<NameComponent>(id, name);
    add<TransformComponent>(id);
    return id;
}

EntityId Registry::createEntityWithId(EntityId id, const std::string& name) {
    if (id == kInvalidEntity) {
        return createEntity(name);
    }
    if (isAlive(id)) {
        setName(id, name);
        return id;
    }
    ensureAliveSlot(id);
    if (id >= nextId_) {
        nextId_ = id + 1;
    }
    alive_[id] = 1;
    entityDenseIndex_[id] = static_cast<uint32_t>(entities_.size());
    entities_.push_back(id);

    add<NameComponent>(id, name);
    add<TransformComponent>(id);
    return id;
}

void Registry::detachFromParent(EntityId child) {
    auto* hc = tryGet<HierarchyComponent>(child);
    if (!hc || hc->parent == kInvalidEntity) return;
    if (auto* phc = tryGet<HierarchyComponent>(hc->parent)) {
        auto& siblings = phc->children;
        siblings.erase(std::remove(siblings.begin(), siblings.end(), child), siblings.end());
    }
    hc->parent = kInvalidEntity;
}

void Registry::destroyEntity(EntityId entity) {
    if (!isAlive(entity)) return;

    detachFromParent(entity);

    // Collect full subtree iteratively to avoid stack overflow on deep hierarchies.
    std::vector<EntityId> toDestroy;
    std::stack<EntityId> stack;
    stack.push(entity);
    while (!stack.empty()) {
        const EntityId curr = stack.top();
        stack.pop();
        if (!isAlive(curr)) continue;
        toDestroy.push_back(curr);
        if (auto* hc = tryGet<HierarchyComponent>(curr)) {
            for (EntityId child : hc->children) {
                stack.push(child);
            }
            hc->children.clear();
        }
    }

    for (EntityId id : toDestroy) {
        if (!isAlive(id)) continue;
        for (auto& [type, poolPtr] : pools_) {
            poolPtr->remove(id);
        }
        const uint32_t denseIdx = entityDenseIndex_[id];
        const uint32_t lastIdx = static_cast<uint32_t>(entities_.size() - 1);
        const EntityId lastEnt = entities_[lastIdx];
        if (denseIdx != lastIdx) {
            entities_[denseIdx] = lastEnt;
            entityDenseIndex_[lastEnt] = denseIdx;
        }
        entities_.pop_back();
        alive_[id] = 0;
    }
}

EntityId Registry::duplicateEntity(EntityId src) {
    if (!isAlive(src)) return kInvalidEntity;

    const std::string baseName = getName(src);
    const EntityId dst = createEntity(baseName + " Copy");
    const std::type_index hierType(typeid(HierarchyComponent));
    const std::type_index nameType(typeid(NameComponent));

    for (auto& [type, poolPtr] : pools_) {
        if (type == hierType || type == nameType) continue;
        poolPtr->copyComponent(src, dst);
    }

    if (auto* dstTf = tryGet<TransformComponent>(dst)) {
        dstTf->dirty = true;
    }

    const EntityId parent = getParent(src);
    if (parent != kInvalidEntity) {
        setParent(dst, parent);
    }

    // Recursively duplicate children.
    const std::vector<EntityId> childrenCopy = getChildren(src);
    for (EntityId child : childrenCopy) {
        const EntityId childDup = duplicateEntity(child);
        if (childDup != kInvalidEntity) {
            setParent(childDup, dst);
        }
    }
    return dst;
}

bool Registry::isAlive(EntityId entity) const {
    return entity != kInvalidEntity && entity < alive_.size() && alive_[entity] != 0;
}

bool Registry::isDescendant(EntityId potentialParent, EntityId entity) const {
    EntityId curr = potentialParent;
    size_t guard = 0;
    while (curr != kInvalidEntity && guard < entities_.size() + 1) {
        if (curr == entity) return true;
        curr = getParent(curr);
        ++guard;
    }
    return false;
}

void Registry::setParent(EntityId child, EntityId parent) {
    if (!isAlive(child) || child == parent) return;
    if (parent != kInvalidEntity && (!isAlive(parent) || isDescendant(parent, child))) return;

    detachFromParent(child);

    auto& childHier = has<HierarchyComponent>(child)
        ? get<HierarchyComponent>(child)
        : add<HierarchyComponent>(child);
    childHier.parent = parent;

    if (parent != kInvalidEntity) {
        auto& parentHier = has<HierarchyComponent>(parent)
            ? get<HierarchyComponent>(parent)
            : add<HierarchyComponent>(parent);
        auto& kids = parentHier.children;
        if (std::find(kids.begin(), kids.end(), child) == kids.end()) {
            kids.push_back(child);
        }
    }

    if (auto* tf = tryGet<TransformComponent>(child)) {
        tf->dirty = true;
    }
}

EntityId Registry::getParent(EntityId child) const {
    const auto* hc = tryGet<HierarchyComponent>(child);
    return hc ? hc->parent : kInvalidEntity;
}

const std::vector<EntityId>& Registry::getChildren(EntityId parent) const {
    const auto* hc = tryGet<HierarchyComponent>(parent);
    return hc ? hc->children : emptyChildren();
}

std::string Registry::getName(EntityId entity) const {
    const auto* nc = tryGet<NameComponent>(entity);
    return nc ? nc->name : std::string{};
}

void Registry::setName(EntityId entity, const std::string& name) {
    if (!isAlive(entity)) return;
    if (auto* nc = tryGet<NameComponent>(entity)) {
        nc->name = name;
    } else {
        add<NameComponent>(entity, name);
    }
}

EntityId Registry::findByName(const std::string& name) const {
    const auto* pool = findPool<NameComponent>();
    if (!pool) return kInvalidEntity;
    const auto& ents = pool->entities();
    const auto& data = pool->data();
    for (size_t i = 0; i < ents.size(); ++i) {
        if (data[i].name == name) return ents[i];
    }
    return kInvalidEntity;
}

void Registry::snapshotPrevTransforms() {
    each<TransformComponent>([](EntityId, TransformComponent& tf) {
        tf.prevWorld = tf.world;
    });
}

void Registry::updateHierarchy() {
    struct Node {
        EntityId id;
        glm::mat4 parentWorld;
        bool parentDirty;
    };

    std::vector<Node> stack;
    stack.reserve(entities_.size());

    // Push root entities (no parent or invalid parent).
    for (EntityId id : entities_) {
        const EntityId parent = getParent(id);
        if (parent == kInvalidEntity || !isAlive(parent)) {
            stack.push_back(Node{id, glm::mat4(1.0f), false});
        }
    }

    while (!stack.empty()) {
        const Node node = stack.back();
        stack.pop_back();

        auto* tf = tryGet<TransformComponent>(node.id);
        glm::mat4 world = node.parentWorld;
        bool dirtyNow = node.parentDirty;
        if (tf) {
            if (tf->dirty || node.parentDirty) {
                world = node.parentWorld * tf->localMatrix();
                tf->world = world;
                tf->dirty = false;
                dirtyNow = true;
            } else {
                world = tf->world;
            }
        }

        if (const auto* hc = tryGet<HierarchyComponent>(node.id)) {
            for (EntityId child : hc->children) {
                if (isAlive(child)) {
                    stack.push_back(Node{child, world, dirtyNow});
                }
            }
        }
    }
}

void Registry::clear() {
    for (auto& [type, poolPtr] : pools_) {
        poolPtr->clear();
    }
    entities_.clear();
    alive_.clear();
    entityDenseIndex_.clear();
    nextId_ = 1;
}

} // namespace helios
