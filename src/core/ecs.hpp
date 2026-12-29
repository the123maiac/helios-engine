#pragma once

#include "core/types.hpp"

#include <cassert>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <typeindex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace helios {

class IComponentPool {
public:
    virtual ~IComponentPool() = default;
    virtual bool has(EntityId entity) const = 0;
    virtual void remove(EntityId entity) = 0;
    virtual void clear() = 0;
    virtual void copyComponent(EntityId src, EntityId dst) = 0;
};

template <typename T>
class ComponentPool final : public IComponentPool {
public:
    static constexpr uint32_t kInvalidIndex = std::numeric_limits<uint32_t>::max();

    bool has(EntityId entity) const override {
        return entity < sparse_.size() && sparse_[entity] != kInvalidIndex;
    }

    template <typename... Args>
    T& emplace(EntityId entity, Args&&... args) {
        if (entity >= sparse_.size()) {
            sparse_.resize(static_cast<size_t>(entity) + 1, kInvalidIndex);
        }
        if (sparse_[entity] != kInvalidIndex) {
            T& existing = dense_[sparse_[entity]];
            existing = T(std::forward<Args>(args)...);
            return existing;
        }
        const uint32_t index = static_cast<uint32_t>(dense_.size());
        sparse_[entity] = index;
        entities_.push_back(entity);
        dense_.emplace_back(std::forward<Args>(args)...);
        return dense_.back();
    }

    T& get(EntityId entity) {
        assert(has(entity) && "ComponentPool::get called for missing component");
        return dense_[sparse_[entity]];
    }

    const T& get(EntityId entity) const {
        assert(has(entity) && "ComponentPool::get called for missing component");
        return dense_[sparse_[entity]];
    }

    T* tryGet(EntityId entity) {
        return has(entity) ? &dense_[sparse_[entity]] : nullptr;
    }

    const T* tryGet(EntityId entity) const {
        return has(entity) ? &dense_[sparse_[entity]] : nullptr;
    }

    void remove(EntityId entity) override {
        if (!has(entity)) return;
        const uint32_t removedIdx = sparse_[entity];
        const uint32_t lastIdx = static_cast<uint32_t>(dense_.size() - 1);
        const EntityId lastEntity = entities_[lastIdx];

        if (removedIdx != lastIdx) {
            dense_[removedIdx] = std::move(dense_[lastIdx]);
            entities_[removedIdx] = lastEntity;
            sparse_[lastEntity] = removedIdx;
        }
        dense_.pop_back();
        entities_.pop_back();
        sparse_[entity] = kInvalidIndex;
    }

    void clear() override {
        dense_.clear();
        entities_.clear();
        sparse_.clear();
    }

    void copyComponent(EntityId src, EntityId dst) override {
        if (!has(src)) return;
        emplace(dst, get(src));
    }

    std::vector<EntityId>& entities() { return entities_; }
    const std::vector<EntityId>& entities() const { return entities_; }
    std::vector<T>& data() { return dense_; }
    const std::vector<T>& data() const { return dense_; }
    size_t size() const { return dense_.size(); }

private:
    std::vector<T> dense_;
    std::vector<EntityId> entities_;
    std::vector<uint32_t> sparse_;
};

class Registry {
public:
    Registry() = default;

    EntityId createEntity(const std::string& name = "Entity");
    EntityId createEntityWithId(EntityId id, const std::string& name = "Entity");
    void destroyEntity(EntityId entity);
    EntityId duplicateEntity(EntityId src);
    bool isAlive(EntityId entity) const;

    template <typename T, typename... Args>
    T& add(EntityId entity, Args&&... args) {
        assert(isAlive(entity) && "Registry::add called on invalid entity");
        return getOrCreatePool<T>().emplace(entity, std::forward<Args>(args)...);
    }

    template <typename T>
    T& get(EntityId entity) {
        auto* pool = findPool<T>();
        assert(pool != nullptr && "Registry::get called on missing component pool");
        return pool->get(entity);
    }

    template <typename T>
    const T& get(EntityId entity) const {
        auto* pool = findPool<T>();
        assert(pool != nullptr && "Registry::get called on missing component pool");
        return pool->get(entity);
    }

    template <typename T>
    T* tryGet(EntityId entity) {
        auto* pool = findPool<T>();
        return pool ? pool->tryGet(entity) : nullptr;
    }

    template <typename T>
    const T* tryGet(EntityId entity) const {
        auto* pool = findPool<T>();
        return pool ? pool->tryGet(entity) : nullptr;
    }

    template <typename T>
    bool has(EntityId entity) const {
        auto* pool = findPool<T>();
        return pool ? pool->has(entity) : false;
    }

    template <typename T>
    void remove(EntityId entity) {
        auto* pool = findPool<T>();
        if (pool) pool->remove(entity);
    }

    // Callback signature: void(EntityId, T&)
    template <typename T, typename Fn>
    void each(Fn&& fn) {
        auto* pool = findPool<T>();
        if (!pool) return;
        auto& ents = pool->entities();
        auto& data = pool->data();
        const size_t n = ents.size();
        for (size_t i = 0; i < n; ++i) {
            fn(ents[i], data[i]);
        }
    }

    template <typename T, typename Fn>
    void each(Fn&& fn) const {
        auto* pool = findPool<T>();
        if (!pool) return;
        const auto& ents = pool->entities();
        const auto& data = pool->data();
        const size_t n = ents.size();
        for (size_t i = 0; i < n; ++i) {
            fn(ents[i], data[i]);
        }
    }

    template <typename T>
    const ComponentPool<T>* pool() const {
        return findPool<T>();
    }

    void setParent(EntityId child, EntityId parent);
    EntityId getParent(EntityId child) const;
    const std::vector<EntityId>& getChildren(EntityId parent) const;

    std::string getName(EntityId entity) const;
    void setName(EntityId entity, const std::string& name);

    EntityId findByName(const std::string& name) const;
    void snapshotPrevTransforms();
    void updateHierarchy();

    const std::vector<EntityId>& entities() const { return entities_; }
    size_t entityCount() const { return entities_.size(); }
    void clear();

private:
    template <typename T>
    ComponentPool<T>& getOrCreatePool() {
        const std::type_index key(typeid(T));
        auto it = pools_.find(key);
        if (it == pools_.end()) {
            auto ptr = std::make_unique<ComponentPool<T>>();
            auto* raw = ptr.get();
            pools_.emplace(key, std::move(ptr));
            return *raw;
        }
        return *static_cast<ComponentPool<T>*>(it->second.get());
    }

    template <typename T>
    ComponentPool<T>* findPool() {
        auto it = pools_.find(std::type_index(typeid(T)));
        return (it != pools_.end()) ? static_cast<ComponentPool<T>*>(it->second.get()) : nullptr;
    }

    template <typename T>
    const ComponentPool<T>* findPool() const {
        auto it = pools_.find(std::type_index(typeid(T)));
        return (it != pools_.end()) ? static_cast<const ComponentPool<T>*>(it->second.get()) : nullptr;
    }

    void ensureAliveSlot(EntityId id);
    void detachFromParent(EntityId child);
    bool isDescendant(EntityId potentialParent, EntityId entity) const;

    EntityId nextId_ = 1;
    std::vector<EntityId> entities_;
    std::vector<uint8_t> alive_;
    std::vector<uint32_t> entityDenseIndex_;
    std::unordered_map<std::type_index, std::unique_ptr<IComponentPool>> pools_;
};

} // namespace helios
