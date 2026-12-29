#include "systems/scripting.hpp"

#include "core/log.hpp"

#include <lua.h>
#include <luacode.h>
#include <lualib.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <unordered_set>

namespace helios {

namespace {

constexpr const char* kCtxRegistryKey = "helios_script_ctx";

template <typename CtxType>
CtxType* getCtx(lua_State* L) {
    lua_getfield(L, LUA_REGISTRYINDEX, kCtxRegistryKey);
    auto* ctx = static_cast<CtxType*>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    return ctx;
}

bool readTextFile(const std::string& path, std::string& out) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) return false;
    std::ostringstream oss;
    oss << ifs.rdbuf();
    out = oss.str();
    return true;
}

struct LuaTimerMirror {
    float remaining = 0.0f;
    int funcRef = -1;
    lua_State* thread = nullptr;
    EntityId entity = kInvalidEntity;
};

struct LuaCtx {
    Registry* registry = nullptr;
    RenderSettings* settings = nullptr;
    IAudioSystem* audio = nullptr;
    KeyQueryCallback* keyQuery = nullptr;
    ScriptBridgeCallbacks* bridge = nullptr;
    std::vector<LuaTimerMirror>* timers = nullptr;
    EntityId currentEntity = kInvalidEntity;
    float dt = 0.0f;
    float totalTime = 0.0f;
};

int l_getEntityPos(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const EntityId id = static_cast<EntityId>(luaL_checkinteger(L, 1));
    if (ctx && ctx->registry && ctx->registry->isAlive(id)) {
        if (const auto* t = ctx->registry->tryGet<TransformComponent>(id)) {
            lua_pushnumber(L, t->position.x);
            lua_pushnumber(L, t->position.y);
            lua_pushnumber(L, t->position.z);
            return 3;
        }
    }
    lua_pushnumber(L, 0.0); lua_pushnumber(L, 0.0); lua_pushnumber(L, 0.0);
    return 3;
}

int l_setEntityPos(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const EntityId id = static_cast<EntityId>(luaL_checkinteger(L, 1));
    const float x = static_cast<float>(luaL_checknumber(L, 2));
    const float y = static_cast<float>(luaL_checknumber(L, 3));
    const float z = static_cast<float>(luaL_checknumber(L, 4));
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return 0;
    if (ctx && ctx->registry && ctx->registry->isAlive(id)) {
        if (auto* t = ctx->registry->tryGet<TransformComponent>(id)) {
            t->position = glm::vec3(x, y, z);
            t->dirty = true;
        }
    }
    return 0;
}

int l_getEntityRot(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const EntityId id = static_cast<EntityId>(luaL_checkinteger(L, 1));
    if (ctx && ctx->registry && ctx->registry->isAlive(id)) {
        if (const auto* t = ctx->registry->tryGet<TransformComponent>(id)) {
            const glm::vec3 euler = glm::eulerAngles(glm::normalize(t->rotation));
            lua_pushnumber(L, euler.x);
            lua_pushnumber(L, euler.y);
            lua_pushnumber(L, euler.z);
            return 3;
        }
    }
    lua_pushnumber(L, 0.0); lua_pushnumber(L, 0.0); lua_pushnumber(L, 0.0);
    return 3;
}

int l_setEntityRot(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const EntityId id = static_cast<EntityId>(luaL_checkinteger(L, 1));
    const float rx = static_cast<float>(luaL_checknumber(L, 2));
    const float ry = static_cast<float>(luaL_checknumber(L, 3));
    const float rz = static_cast<float>(luaL_checknumber(L, 4));
    if (!std::isfinite(rx) || !std::isfinite(ry) || !std::isfinite(rz)) return 0;
    if (ctx && ctx->registry && ctx->registry->isAlive(id)) {
        if (auto* t = ctx->registry->tryGet<TransformComponent>(id)) {
            const glm::quat q(glm::vec3(rx, ry, rz));
            if (glm::dot(q, q) > 1e-8f) {
                t->rotation = glm::normalize(q);
                t->dirty = true;
            }
        }
    }
    return 0;
}

int l_getEntityScale(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const EntityId id = static_cast<EntityId>(luaL_checkinteger(L, 1));
    if (ctx && ctx->registry && ctx->registry->isAlive(id)) {
        if (const auto* t = ctx->registry->tryGet<TransformComponent>(id)) {
            lua_pushnumber(L, t->scale.x);
            lua_pushnumber(L, t->scale.y);
            lua_pushnumber(L, t->scale.z);
            return 3;
        }
    }
    lua_pushnumber(L, 1.0); lua_pushnumber(L, 1.0); lua_pushnumber(L, 1.0);
    return 3;
}

int l_setEntityScale(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const EntityId id = static_cast<EntityId>(luaL_checkinteger(L, 1));
    const float sx = static_cast<float>(luaL_checknumber(L, 2));
    const float sy = static_cast<float>(luaL_checknumber(L, 3));
    const float sz = static_cast<float>(luaL_checknumber(L, 4));
    if (!std::isfinite(sx) || !std::isfinite(sy) || !std::isfinite(sz)) return 0;
    if (ctx && ctx->registry && ctx->registry->isAlive(id)) {
        if (auto* t = ctx->registry->tryGet<TransformComponent>(id)) {
            t->scale = glm::vec3(
                std::max(1e-4f, std::abs(sx)),
                std::max(1e-4f, std::abs(sy)),
                std::max(1e-4f, std::abs(sz)));
            t->dirty = true;
        }
    }
    return 0;
}

int l_getLightIntensity(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const EntityId id = static_cast<EntityId>(luaL_checkinteger(L, 1));
    if (ctx && ctx->registry && ctx->registry->isAlive(id)) {
        if (const auto* l = ctx->registry->tryGet<LightComponent>(id)) {
            lua_pushnumber(L, l->intensity);
            return 1;
        }
    }
    lua_pushnumber(L, 0.0);
    return 1;
}

int l_setLightIntensity(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const EntityId id = static_cast<EntityId>(luaL_checkinteger(L, 1));
    const float intensity = static_cast<float>(luaL_checknumber(L, 2));
    if (ctx && ctx->registry && ctx->registry->isAlive(id)) {
        if (auto* l = ctx->registry->tryGet<LightComponent>(id)) {
            l->intensity = std::max(0.0f, intensity);
        }
    }
    return 0;
}

int l_setLightColor(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const EntityId id = static_cast<EntityId>(luaL_checkinteger(L, 1));
    const float r = static_cast<float>(luaL_checknumber(L, 2));
    const float g = static_cast<float>(luaL_checknumber(L, 3));
    const float b = static_cast<float>(luaL_checknumber(L, 4));
    if (ctx && ctx->registry && ctx->registry->isAlive(id)) {
        if (auto* l = ctx->registry->tryGet<LightComponent>(id)) {
            l->color = glm::max(glm::vec3(r, g, b), glm::vec3(0.0f));
        }
    }
    return 0;
}

int l_getTime(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    lua_pushnumber(L, ctx ? ctx->totalTime : 0.0);
    return 1;
}

int l_getDeltaTime(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    lua_pushnumber(L, ctx ? ctx->dt : 0.0);
    return 1;
}

int l_getTimeOfDay(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    lua_pushnumber(L, (ctx && ctx->settings) ? ctx->settings->timeOfDay : 12.0);
    return 1;
}

int l_setTimeOfDay(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const float tod = static_cast<float>(luaL_checknumber(L, 1));
    if (ctx && ctx->settings) {
        float wrapped = std::fmod(tod, 24.0f);
        if (wrapped < 0.0f) wrapped += 24.0f;
        ctx->settings->timeOfDay = wrapped;
    }
    return 0;
}

int l_isKeyDown(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const char* name = luaL_checkstring(L, 1);
    bool down = false;
    if (ctx && ctx->keyQuery && *ctx->keyQuery && name) {
        down = (*ctx->keyQuery)(name);
    }
    lua_pushboolean(L, down ? 1 : 0);
    return 1;
}

int l_log(lua_State* L) {
    const char* msg = luaL_checkstring(L, 1);
    if (msg) Log::info("Luau", msg);
    return 0;
}

int l_playSound(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const char* name = luaL_checkstring(L, 1);
    const float vol = static_cast<float>(luaL_optnumber(L, 2, 1.0));
    if (ctx && ctx->audio && name) {
        if (lua_gettop(L) >= 5) {
            const float x = static_cast<float>(luaL_checknumber(L, 3));
            const float y = static_cast<float>(luaL_checknumber(L, 4));
            const float z = static_cast<float>(luaL_checknumber(L, 5));
            ctx->audio->playSpatialOneShot(name, glm::vec3(x, y, z), vol);
        } else {
            ctx->audio->playOneShot(name, vol);
        }
    }
    return 0;
}

int l_findEntity(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const char* name = luaL_checkstring(L, 1);
    EntityId id = kInvalidEntity;
    if (ctx && ctx->registry && name) id = ctx->registry->findByName(name);
    lua_pushinteger(L, static_cast<int>(id));
    return 1;
}

int l_getEntityName(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const EntityId id = static_cast<EntityId>(luaL_checkinteger(L, 1));
    if (ctx && ctx->registry && ctx->registry->isAlive(id)) {
        const std::string name = ctx->registry->getName(id);
        lua_pushstring(L, name.c_str());
    } else {
        lua_pushstring(L, "");
    }
    return 1;
}

// --- Helios Engine 3.0 extended gameplay & UI bindings ---

int l_raycast(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const float ox = static_cast<float>(luaL_checknumber(L, 1));
    const float oy = static_cast<float>(luaL_checknumber(L, 2));
    const float oz = static_cast<float>(luaL_checknumber(L, 3));
    const float dx = static_cast<float>(luaL_checknumber(L, 4));
    const float dy = static_cast<float>(luaL_checknumber(L, 5));
    const float dz = static_cast<float>(luaL_checknumber(L, 6));
    const float maxDist = static_cast<float>(luaL_optnumber(L, 7, 100.0));
    if (ctx && ctx->bridge && ctx->bridge->raycast) {
        const RaycastHit h = ctx->bridge->raycast({ox, oy, oz}, {dx, dy, dz}, maxDist);
        lua_pushboolean(L, h.hit ? 1 : 0);
        lua_pushinteger(L, static_cast<int>(h.entity));
        lua_pushnumber(L, h.distance);
        lua_pushnumber(L, h.position.x);
        lua_pushnumber(L, h.position.y);
        lua_pushnumber(L, h.position.z);
        return 6;
    }
    lua_pushboolean(L, 0); lua_pushinteger(L, 0); lua_pushnumber(L, 0.0);
    lua_pushnumber(L, 0.0); lua_pushnumber(L, 0.0); lua_pushnumber(L, 0.0);
    return 6;
}

int l_spawnEntity(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const char* name = luaL_checkstring(L, 1);
    const char* mesh = luaL_optstring(L, 2, "Cube");
    const char* mat  = luaL_optstring(L, 3, "CarvedMarble");
    const float x = static_cast<float>(luaL_optnumber(L, 4, 0.0));
    const float y = static_cast<float>(luaL_optnumber(L, 5, 1.0));
    const float z = static_cast<float>(luaL_optnumber(L, 6, 0.0));
    EntityId id = kInvalidEntity;
    if (ctx && ctx->bridge && ctx->bridge->spawnEntity) {
        id = ctx->bridge->spawnEntity(name ? name : "Entity", mesh ? mesh : "Cube", mat ? mat : "", {x, y, z});
    }
    lua_pushinteger(L, static_cast<int>(id));
    return 1;
}

int l_spawnPrefab(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const char* path = luaL_checkstring(L, 1);
    const float x = static_cast<float>(luaL_optnumber(L, 2, 0.0));
    const float y = static_cast<float>(luaL_optnumber(L, 3, 0.0));
    const float z = static_cast<float>(luaL_optnumber(L, 4, 0.0));
    EntityId id = kInvalidEntity;
    if (ctx && ctx->bridge && ctx->bridge->spawnPrefab && path) {
        id = ctx->bridge->spawnPrefab(path, {x, y, z});
    }
    lua_pushinteger(L, static_cast<int>(id));
    return 1;
}

int l_destroyEntity(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const EntityId id = static_cast<EntityId>(luaL_checkinteger(L, 1));
    if (ctx && ctx->bridge && ctx->bridge->destroyEntity) {
        ctx->bridge->destroyEntity(id);
    }
    return 0;
}

int l_applyImpulse(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const EntityId id = static_cast<EntityId>(luaL_checkinteger(L, 1));
    const float ix = static_cast<float>(luaL_checknumber(L, 2));
    const float iy = static_cast<float>(luaL_checknumber(L, 3));
    const float iz = static_cast<float>(luaL_checknumber(L, 4));
    if (ctx && ctx->bridge && ctx->bridge->applyImpulse) {
        ctx->bridge->applyImpulse(id, {ix, iy, iz});
    }
    return 0;
}

int l_setVelocity(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const EntityId id = static_cast<EntityId>(luaL_checkinteger(L, 1));
    const float vx = static_cast<float>(luaL_checknumber(L, 2));
    const float vy = static_cast<float>(luaL_checknumber(L, 3));
    const float vz = static_cast<float>(luaL_checknumber(L, 4));
    if (ctx && ctx->bridge && ctx->bridge->setVelocity) {
        ctx->bridge->setVelocity(id, {vx, vy, vz});
    }
    return 0;
}

int l_getEntityVelocity(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const EntityId id = static_cast<EntityId>(luaL_checkinteger(L, 1));
    glm::vec3 v(0.0f);
    if (ctx && ctx->bridge && ctx->bridge->getVelocity) {
        v = ctx->bridge->getVelocity(id);
    }
    lua_pushnumber(L, v.x); lua_pushnumber(L, v.y); lua_pushnumber(L, v.z);
    return 3;
}

int l_cameraShake(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const float intensity = static_cast<float>(luaL_checknumber(L, 1));
    const float duration = static_cast<float>(luaL_optnumber(L, 2, 0.25));
    if (ctx && ctx->bridge && ctx->bridge->cameraShake) {
        ctx->bridge->cameraShake(intensity, duration);
    }
    return 0;
}

int l_drawHudRect(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    if (!ctx || !ctx->bridge || !ctx->bridge->pushHudItem) return 0;
    HudItem item;
    item.isText = false;
    item.x = static_cast<float>(luaL_checknumber(L, 1));
    item.y = static_cast<float>(luaL_checknumber(L, 2));
    item.w = static_cast<float>(luaL_checknumber(L, 3));
    item.h = static_cast<float>(luaL_checknumber(L, 4));
    item.color.r = static_cast<float>(luaL_optnumber(L, 5, 1.0));
    item.color.g = static_cast<float>(luaL_optnumber(L, 6, 1.0));
    item.color.b = static_cast<float>(luaL_optnumber(L, 7, 1.0));
    item.color.a = static_cast<float>(luaL_optnumber(L, 8, 0.8));
    item.normalized = true;
    ctx->bridge->pushHudItem(item);
    return 0;
}

int l_drawHudText(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    if (!ctx || !ctx->bridge || !ctx->bridge->pushHudItem) return 0;
    HudItem item;
    item.isText = true;
    item.x = static_cast<float>(luaL_checknumber(L, 1));
    item.y = static_cast<float>(luaL_checknumber(L, 2));
    const char* txt = luaL_checkstring(L, 3);
    item.text = txt ? txt : "";
    item.color.r = static_cast<float>(luaL_optnumber(L, 4, 1.0));
    item.color.g = static_cast<float>(luaL_optnumber(L, 5, 1.0));
    item.color.b = static_cast<float>(luaL_optnumber(L, 6, 1.0));
    item.color.a = static_cast<float>(luaL_optnumber(L, 7, 1.0));
    item.scale = static_cast<float>(luaL_optnumber(L, 8, 1.0));
    item.normalized = true;
    ctx->bridge->pushHudItem(item);
    return 0;
}

int l_playAnimation(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const EntityId id = static_cast<EntityId>(luaL_checkinteger(L, 1));
    const char* clip = luaL_checkstring(L, 2);
    const float blendSec = static_cast<float>(luaL_optnumber(L, 3, 0.25));
    const bool loop = lua_isnoneornil(L, 4) ? true : (lua_toboolean(L, 4) != 0);
    if (clip && ctx && ctx->registry && ctx->registry->isAlive(id)) {
        if (ctx->bridge && ctx->bridge->playAnimation) {
            ctx->bridge->playAnimation(id, clip, blendSec);
        } else if (auto* anim = ctx->registry->tryGet<AnimatorComponent>(id)) {
            anim->blendFromClip = anim->clipName;
            anim->blendFromTime = anim->time;
            anim->blendDuration = std::max(0.05f, blendSec);
            anim->blendAlpha = anim->blendFromClip.empty() ? 1.0f : 0.0f;
            anim->clipName = clip;
            anim->time = 0.0f;
            anim->loop = loop;
            anim->playing = true;
        }
    }
    return 0;
}

int l_after(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const float sec = std::max(0.0f, static_cast<float>(luaL_checknumber(L, 1)));
    luaL_checktype(L, 2, LUA_TFUNCTION);
    if (!ctx || !ctx->timers) return 0;
    if (ctx->timers->size() >= 128) return 0;
    lua_pushvalue(L, 2);
    const int ref = lua_ref(L, -1);
    lua_pop(L, 1);
    ctx->timers->push_back(LuaTimerMirror{sec, ref, L, ctx->currentEntity});
    return 0;
}

const luaL_Reg kEngineLib[] = {
    {"getEntityPos", l_getEntityPos},
    {"setEntityPos", l_setEntityPos},
    {"getEntityRot", l_getEntityRot},
    {"setEntityRot", l_setEntityRot},
    {"getEntityScale", l_getEntityScale},
    {"setEntityScale", l_setEntityScale},
    {"getLightIntensity", l_getLightIntensity},
    {"setLightIntensity", l_setLightIntensity},
    {"setLightColor", l_setLightColor},
    {"getTime", l_getTime},
    {"getDeltaTime", l_getDeltaTime},
    {"getTimeOfDay", l_getTimeOfDay},
    {"setTimeOfDay", l_setTimeOfDay},
    {"isKeyDown", l_isKeyDown},
    {"log", l_log},
    {"playSound", l_playSound},
    {"findEntity", l_findEntity},
    {"getEntityName", l_getEntityName},
    // v3 gameplay / physics / HUD / animation / timers
    {"raycast", l_raycast},
    {"spawnEntity", l_spawnEntity},
    {"spawnPrefab", l_spawnPrefab},
    {"destroyEntity", l_destroyEntity},
    {"applyImpulse", l_applyImpulse},
    {"setVelocity", l_setVelocity},
    {"getEntityVelocity", l_getEntityVelocity},
    {"cameraShake", l_cameraShake},
    {"drawHudRect", l_drawHudRect},
    {"drawHudText", l_drawHudText},
    {"playAnimation", l_playAnimation},
    {"after", l_after},
    {nullptr, nullptr}
};

} // namespace

ScriptingSystem::ScriptingSystem() = default;

ScriptingSystem::~ScriptingSystem() {
    shutdown();
}

void ScriptingSystem::registerBindings() {
    static_assert(sizeof(Context) == sizeof(LuaCtx));
    static_assert(sizeof(PendingTimer) == sizeof(LuaTimerMirror));
    lua_pushlightuserdata(L_, &ctx_);
    lua_setfield(L_, LUA_REGISTRYINDEX, kCtxRegistryKey);

    lua_newtable(L_);
    luaL_register(L_, nullptr, kEngineLib);
    lua_setglobal(L_, "engine");
}

bool ScriptingSystem::init() {
    if (initialized_) return true;
    L_ = luaL_newstate();
    if (!L_) {
        HELIOS_ERROR("Luau", "Failed to create Luau VM state.");
        return false;
    }
    luaL_openlibs(L_);
    registerBindings();
    luaL_sandbox(L_);
    initialized_ = true;
    HELIOS_INFO("Luau", "Luau scripting VM initialized (sandboxed, v3 API + hot-reload).");
    return true;
}

void ScriptingSystem::shutdown() {
    if (!initialized_) return;
    if (L_) {
        for (auto& tm : timers_) {
            if (tm.funcRef >= 0 && tm.thread) lua_unref(tm.thread, tm.funcRef);
        }
    }
    timers_.clear();
    collisions_.clear();
    for (auto& [id, inst] : instances_) releaseInstance(inst);
    instances_.clear();
    if (L_) {
        lua_close(L_);
        L_ = nullptr;
    }
    initialized_ = false;
}

void ScriptingSystem::releaseInstance(ScriptInstance& inst) {
    if (L_ && inst.threadRef >= 0) {
        for (auto it = timers_.begin(); it != timers_.end();) {
            if (it->thread == inst.thread) {
                if (it->funcRef >= 0) lua_unref(it->thread, it->funcRef);
                it = timers_.erase(it);
            } else {
                ++it;
            }
        }
        lua_unref(L_, inst.threadRef);
    }
    inst.threadRef = -1;
    inst.thread = nullptr;
    inst.started = false;
    inst.failed = false;
}

void ScriptingSystem::notifyCollision(EntityId a, EntityId b, const glm::vec3& contactPos, float impactSpeed) {
    if (collisions_.size() < 32) {
        collisions_.push_back(PendingCollision{a, b, contactPos, impactSpeed});
    }
}

std::string ScriptingSystem::resolveScriptPath(const std::string& path) const {
    namespace fs = std::filesystem;
    if (path.empty()) return {};
    const fs::path p(path);
    std::error_code ec;
    if (p.is_absolute() && fs::exists(p, ec)) return p.string();
    const fs::path candidates[] = {
        p,
        fs::path("assets/scripts") / p,
        fs::path("engine") / p,
        fs::path("engine/assets/scripts") / p,
        fs::path("../..") / p,
        fs::path("../../assets/scripts") / p.filename()
    };
    for (const auto& c : candidates) {
        ec.clear();
        if (fs::exists(c, ec)) return fs::weakly_canonical(c, ec).string();
    }
    return path;
}

bool ScriptingSystem::compileAndLoad(EntityId entity, ScriptComponent& sc, ScriptInstance& inst) {
    releaseInstance(inst);
    inst.scriptPath = sc.scriptPath;
    inst.resolvedPath = resolveScriptPath(sc.scriptPath);

    std::string source;
    if (!readTextFile(inst.resolvedPath, source)) {
        sc.errorState = true;
        sc.lastError = "Script file not found: " + sc.scriptPath;
        inst.failed = true;
        HELIOS_ERROR("Luau", "Entity {} ({}): {}", entity, sc.scriptPath, sc.lastError);
        return false;
    }
    std::error_code ec;
    inst.lastWriteTime = std::filesystem::last_write_time(inst.resolvedPath, ec);

    size_t bytecodeSize = 0;
    char* bytecode = luau_compile(source.data(), source.size(), nullptr, &bytecodeSize);
    if (!bytecode) {
        sc.errorState = true;
        sc.lastError = "luau_compile returned null bytecode";
        inst.failed = true;
        HELIOS_ERROR("Luau", "Entity {} ({}): {}", entity, sc.scriptPath, sc.lastError);
        return false;
    }

    lua_State* T = lua_newthread(L_);
    inst.threadRef = lua_ref(L_, -1);
    lua_pop(L_, 1);
    inst.thread = T;
    luaL_sandboxthread(T);

    const std::string chunkName = "@" + sc.scriptPath;
    const int loadStatus = luau_load(T, chunkName.c_str(), bytecode, bytecodeSize, 0);
    std::free(bytecode);
    if (loadStatus != LUA_OK) {
        const char* err = lua_tostring(T, -1);
        sc.errorState = true;
        sc.lastError = err ? err : "Unknown Luau load error";
        lua_pop(T, 1);
        inst.failed = true;
        HELIOS_ERROR("Luau", "Compile/load error on entity {} ({}): {}", entity, sc.scriptPath, sc.lastError);
        return false;
    }
    if (lua_pcall(T, 0, 0, 0) != LUA_OK) {
        const char* err = lua_tostring(T, -1);
        sc.errorState = true;
        sc.lastError = err ? err : "Unknown Luau runtime error";
        lua_pop(T, 1);
        inst.failed = true;
        HELIOS_ERROR("Luau", "Init error on entity {} ({}): {}", entity, sc.scriptPath, sc.lastError);
        return false;
    }

    sc.errorState = false;
    sc.lastError.clear();
    inst.failed = false;
    inst.started = false;
    return true;
}

void ScriptingSystem::reloadScript(const std::string& path) {
    for (auto& [entity, inst] : instances_) {
        if (inst.scriptPath == path || inst.resolvedPath == path) {
            inst.lastWriteTime = std::filesystem::file_time_type{};
            releaseInstance(inst);
        }
    }
}

void ScriptingSystem::reloadAll() {
    for (auto& [entity, inst] : instances_) {
        releaseInstance(inst);
        inst.lastWriteTime = std::filesystem::file_time_type{};
    }
    instances_.clear();
    HELIOS_INFO("Luau", "All Luau scripts queued for reload.");
}

void ScriptingSystem::update(
    Registry& registry,
    RenderSettings& settings,
    IAudioSystem* audio,
    float dt,
    float totalTime) {
    if (!initialized_ || !L_) return;

    ctx_.registry = &registry;
    ctx_.settings = &settings;
    ctx_.audio = audio;
    ctx_.keyQuery = &keyQuery_;
    ctx_.bridge = &bridge_;
    ctx_.timers = &timers_;
    ctx_.dt = dt;
    ctx_.totalTime = totalTime;

    hotReloadTimer_ += dt;
    const bool checkHotReload = (hotReloadTimer_ >= 0.35f);
    if (checkHotReload) hotReloadTimer_ = 0.0f;

    // Only trigger a recompile on a failed script when its file actually changes (or on reloadScript/reloadAll),
    // preventing per-frame compile/log spam while keeping instant hot-reload recovery!
    bool checkFailedHotReload = false;
    if (checkHotReload) {
        checkFailedHotReload = true;
    }

    std::unordered_set<EntityId> activeEntities;
    registry.each<ScriptComponent>([&](EntityId entity, ScriptComponent& sc) {
        activeEntities.insert(entity);
        if (!sc.enabled || sc.scriptPath.empty()) return;

        ctx_.currentEntity = entity;
        auto& inst = instances_[entity];
        const bool pathChanged = (inst.scriptPath != sc.scriptPath);
        bool needsLoad = pathChanged || (!inst.failed && inst.thread == nullptr);
        if (!needsLoad && checkFailedHotReload && !inst.resolvedPath.empty()) {
            std::error_code ec;
            const bool exists = std::filesystem::exists(inst.resolvedPath, ec);
            if (exists && !ec) {
                const auto wt = std::filesystem::last_write_time(inst.resolvedPath, ec);
                if (!ec && wt != inst.lastWriteTime) {
                    HELIOS_INFO("Luau", "Hot-reloading script '{}' for entity {}.", sc.scriptPath, entity);
                    needsLoad = true;
                }
            }
        }
        if (needsLoad && !compileAndLoad(entity, sc, inst)) return;
        if (inst.failed || !inst.thread) return;

        lua_State* T = inst.thread;
        if (!inst.started) {
            inst.started = true;
            lua_getglobal(T, "onStart");
            if (lua_isfunction(T, -1)) {
                lua_pushinteger(T, static_cast<int>(entity));
                if (lua_pcall(T, 1, 0, 0) != LUA_OK) {
                    const char* err = lua_tostring(T, -1);
                    sc.errorState = true;
                    sc.lastError = err ? err : "Unknown error in onStart";
                    lua_pop(T, 1);
                    inst.failed = true;
                    HELIOS_ERROR("Luau", "onStart error on entity {} ({}): {}", entity, sc.scriptPath, sc.lastError);
                    return;
                }
            } else {
                lua_pop(T, 1);
            }
        }

        lua_getglobal(T, "onUpdate");
        if (lua_isfunction(T, -1)) {
            lua_pushinteger(T, static_cast<int>(entity));
            lua_pushnumber(T, dt);
            if (lua_pcall(T, 2, 0, 0) != LUA_OK) {
                const char* err = lua_tostring(T, -1);
                sc.errorState = true;
                sc.lastError = err ? err : "Unknown error in onUpdate";
                lua_pop(T, 1);
                inst.failed = true;
                HELIOS_ERROR("Luau", "onUpdate error on entity {} ({}): {}", entity, sc.scriptPath, sc.lastError);
            }
        } else {
            lua_pop(T, 1);
        }
    });

    // Dispatch buffered collisions to entity onCollision(entity, otherId, speed, x, y, z)
    if (!collisions_.empty()) {
        std::vector<PendingCollision> local;
        local.swap(collisions_);
        auto fire = [&](EntityId selfId, EntityId otherId, const PendingCollision& c) {
            auto it = instances_.find(selfId);
            if (it == instances_.end() || it->second.failed || !it->second.thread) return;
            if (!registry.isAlive(selfId)) return;
            lua_State* T = it->second.thread;
            lua_getglobal(T, "onCollision");
            if (lua_isfunction(T, -1)) {
                ctx_.currentEntity = selfId;
                lua_pushinteger(T, static_cast<int>(selfId));
                lua_pushinteger(T, static_cast<int>(otherId));
                lua_pushnumber(T, c.impactSpeed);
                lua_pushnumber(T, c.pos.x);
                lua_pushnumber(T, c.pos.y);
                lua_pushnumber(T, c.pos.z);
                if (lua_pcall(T, 6, 0, 0) != LUA_OK) {
                    const char* err = lua_tostring(T, -1);
                    HELIOS_ERROR("Luau", "onCollision error on entity {}: {}", selfId, err ? err : "unknown");
                    lua_pop(T, 1);
                }
            } else {
                lua_pop(T, 1);
            }
        };
        for (const auto& c : local) {
            fire(c.a, c.b, c);
            fire(c.b, c.a, c);
        }
    }

    // Fire due engine.after(sec, fn) timers
    std::vector<PendingTimer> due;
    for (auto it = timers_.begin(); it != timers_.end();) {
        it->remaining -= dt;
        if (it->remaining <= 0.0f) {
            due.push_back(*it);
            it = timers_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto& tm : due) {
        // Re-verify the owning instance still exists and holds the same lua_State* thread
        // (guards against UAF if an earlier callback destroyed the entity or triggered reloadAll).
        auto instIt = instances_.find(tm.entity);
        const bool threadAlive = (instIt != instances_.end() && instIt->second.thread == tm.thread && tm.thread != nullptr);
        if (!threadAlive || tm.funcRef < 0) continue;

        if (registry.isAlive(tm.entity)) {
            ctx_.currentEntity = tm.entity;
            lua_getref(tm.thread, tm.funcRef);
            if (lua_isfunction(tm.thread, -1)) {
                if (lua_pcall(tm.thread, 0, 0, 0) != LUA_OK) {
                    const char* err = lua_tostring(tm.thread, -1);
                    HELIOS_ERROR("Luau", "after() timer error on entity {}: {}", tm.entity, err ? err : "unknown");
                    lua_pop(tm.thread, 1);
                }
            } else {
                lua_pop(tm.thread, 1);
            }
        }
        // Re-check threadAlive before lua_unref in case the callback itself called reloadAll/destroyEntity
        auto instItAfter = instances_.find(tm.entity);
        if (instItAfter != instances_.end() && instItAfter->second.thread == tm.thread) {
            lua_unref(tm.thread, tm.funcRef);
        }
    }

    for (auto it = instances_.begin(); it != instances_.end();) {
        if (activeEntities.find(it->first) == activeEntities.end()) {
            releaseInstance(it->second);
            it = instances_.erase(it);
        } else {
            ++it;
        }
    }

    ctx_.registry = nullptr;
    ctx_.settings = nullptr;
    ctx_.audio = nullptr;
    ctx_.keyQuery = nullptr;
    ctx_.bridge = nullptr;
    ctx_.timers = nullptr;
    ctx_.currentEntity = kInvalidEntity;
}

} // namespace helios
