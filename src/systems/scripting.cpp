#include "systems/scripting.hpp"

#include "core/log.hpp"

#include <lua.h>
#include <luacode.h>
#include <lualib.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <unordered_set>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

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

std::string formatLuaValue(lua_State* L, int idx) {
    const int type = lua_type(L, idx);
    char buf[96];
    switch (type) {
        case LUA_TNIL:
            return "nil";
        case LUA_TBOOLEAN:
            return lua_toboolean(L, idx) ? "true" : "false";
        case LUA_TNUMBER:
            std::snprintf(buf, sizeof(buf), "%.6g", lua_tonumber(L, idx));
            return buf;
        case LUA_TVECTOR:
            if (const auto* v = lua_tovector(L, idx)) {
                std::snprintf(buf, sizeof(buf), "vector(%.3g, %.3g, %.3g)",
                    static_cast<double>(v[0]), static_cast<double>(v[1]), static_cast<double>(v[2]));
                return buf;
            }
            return "vector";
        case LUA_TSTRING: {
            size_t len = 0;
            const char* s = lua_tolstring(L, idx, &len);
            if (!s) return "\"\"";
            constexpr size_t kMaxLen = 180;
            const size_t n = std::min(len, kMaxLen);
            std::string out;
            out.reserve(n + 8);
            out.push_back('"');
            for (size_t i = 0; i < n; ++i) {
                const char c = s[i];
                if (c == '\n') out += "\\n";
                else if (c == '\r') out += "\\r";
                else if (c == '\t') out += "\\t";
                else if (c == '"') out += "\\\"";
                else if (c == '\\') out += "\\\\";
                else if (static_cast<unsigned char>(c) < 0x20) {
                    std::snprintf(buf, sizeof(buf), "\\x%02x", static_cast<unsigned char>(c));
                    out += buf;
                } else {
                    out.push_back(c);
                }
            }
            if (len > kMaxLen) out += "...";
            out.push_back('"');
            return out;
        }
        case LUA_TTABLE:
            return "table";
        case LUA_TFUNCTION:
            return "function";
        case LUA_TUSERDATA:
            return "userdata";
        case LUA_TTHREAD:
            return "thread";
        default: {
            const char* tn = lua_typename(L, type);
            return tn ? tn : "value";
        }
    }
}

ScriptDebugError parseErrorLocation(const std::string& raw, const std::string& function, EntityId entity) {
    ScriptDebugError out;
    out.message = raw;
    out.function = function;
    out.entity = entity;

    // Luau errors look like "path/to/script.luau:12: message".
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] != ':') continue;
        size_t j = i + 1;
        const size_t digitStart = j;
        while (j < raw.size() && std::isdigit(static_cast<unsigned char>(raw[j]))) ++j;
        if (j == digitStart || j >= raw.size() || raw[j] != ':') continue;
        out.script = raw.substr(0, i);
        out.line = std::atoi(raw.substr(digitStart, j - digitStart).c_str());
        out.message = raw.substr(j + 1);
        while (!out.message.empty() && (out.message.front() == ' ' || out.message.front() == '\t')) {
            out.message.erase(out.message.begin());
        }
        break;
    }
    return out;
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
        lua_pushnumber(L, h.normal.x);
        lua_pushnumber(L, h.normal.y);
        lua_pushnumber(L, h.normal.z);
        return 9;
    }
    lua_pushboolean(L, 0); lua_pushinteger(L, 0); lua_pushnumber(L, 0.0);
    lua_pushnumber(L, 0.0); lua_pushnumber(L, 0.0); lua_pushnumber(L, 0.0);
    lua_pushnumber(L, 0.0); lua_pushnumber(L, 1.0); lua_pushnumber(L, 0.0);
    return 9;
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

// --- Helios Engine 3.1 Apex City / FPS / Vehicle bindings ---

int l_wasKeyPressed(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const char* name = luaL_checkstring(L, 1);
    bool pressed = false;
    if (ctx && ctx->bridge && ctx->bridge->wasKeyPressed && name) {
        pressed = ctx->bridge->wasKeyPressed(name);
    }
    lua_pushboolean(L, pressed ? 1 : 0);
    return 1;
}

int l_isMouseDown(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const int btn = static_cast<int>(luaL_optinteger(L, 1, 0));
    bool down = false;
    if (ctx && ctx->bridge && ctx->bridge->isMouseDown) {
        down = ctx->bridge->isMouseDown(btn);
    }
    lua_pushboolean(L, down ? 1 : 0);
    return 1;
}

int l_wasMousePressed(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const int btn = static_cast<int>(luaL_optinteger(L, 1, 0));
    bool pressed = false;
    if (ctx && ctx->bridge && ctx->bridge->wasMousePressed) {
        pressed = ctx->bridge->wasMousePressed(btn);
    }
    lua_pushboolean(L, pressed ? 1 : 0);
    return 1;
}

int l_getCameraPos(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    glm::vec3 p(0.0f);
    if (ctx && ctx->bridge && ctx->bridge->getCameraPos) p = ctx->bridge->getCameraPos();
    lua_pushnumber(L, p.x); lua_pushnumber(L, p.y); lua_pushnumber(L, p.z);
    return 3;
}

int l_getCameraForward(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    glm::vec3 f(0.0f, 0.0f, -1.0f);
    if (ctx && ctx->bridge && ctx->bridge->getCameraForward) f = ctx->bridge->getCameraForward();
    lua_pushnumber(L, f.x); lua_pushnumber(L, f.y); lua_pushnumber(L, f.z);
    return 3;
}

int l_getCameraYawPitch(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    glm::vec2 yp(0.0f);
    if (ctx && ctx->bridge && ctx->bridge->getCameraYawPitch) yp = ctx->bridge->getCameraYawPitch();
    lua_pushnumber(L, yp.x); lua_pushnumber(L, yp.y);
    return 2;
}

int l_setPlayerControlEnabled(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const bool enabled = lua_toboolean(L, 1) != 0;
    if (ctx && ctx->bridge && ctx->bridge->setPlayerControlEnabled) {
        ctx->bridge->setPlayerControlEnabled(enabled);
    }
    return 0;
}

int l_suppressDefaultLmb(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const bool suppress = lua_toboolean(L, 1) != 0;
    if (ctx && ctx->bridge && ctx->bridge->suppressDefaultLmb) {
        ctx->bridge->suppressDefaultLmb(suppress);
    }
    return 0;
}

int l_setCameraOverride(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const bool enabled = lua_toboolean(L, 1) != 0;
    const float x = static_cast<float>(luaL_optnumber(L, 2, 0.0));
    const float y = static_cast<float>(luaL_optnumber(L, 3, 2.0));
    const float z = static_cast<float>(luaL_optnumber(L, 4, 0.0));
    const float yaw = static_cast<float>(luaL_optnumber(L, 5, 0.0));
    const float pitch = static_cast<float>(luaL_optnumber(L, 6, 0.0));
    const float fov = static_cast<float>(luaL_optnumber(L, 7, 65.0));
    const float roll = static_cast<float>(luaL_optnumber(L, 8, 0.0));
    if (ctx && ctx->bridge && ctx->bridge->setCameraOverride) {
        ctx->bridge->setCameraOverride(enabled, {x, y, z}, yaw, pitch, fov, roll);
    }
    return 0;
}

int l_setEntityTint(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const EntityId id = static_cast<EntityId>(luaL_checkinteger(L, 1));
    const float r = static_cast<float>(luaL_optnumber(L, 2, 1.0));
    const float g = static_cast<float>(luaL_optnumber(L, 3, 1.0));
    const float b = static_cast<float>(luaL_optnumber(L, 4, 1.0));
    const float a = static_cast<float>(luaL_optnumber(L, 5, 1.0));
    if (ctx && ctx->bridge && ctx->bridge->setEntityTint) {
        ctx->bridge->setEntityTint(id, {r, g, b, a});
    }
    return 0;
}

int l_setEntityVisible(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const EntityId id = static_cast<EntityId>(luaL_checkinteger(L, 1));
    const bool visible = lua_toboolean(L, 2) != 0;
    if (ctx && ctx->bridge && ctx->bridge->setEntityVisible) {
        ctx->bridge->setEntityVisible(id, visible);
    }
    return 0;
}

int l_getTerrainHeight(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const float x = static_cast<float>(luaL_checknumber(L, 1));
    const float z = static_cast<float>(luaL_checknumber(L, 2));
    float h = 0.0f;
    if (ctx && ctx->bridge && ctx->bridge->getTerrainHeight) {
        h = ctx->bridge->getTerrainHeight(x, z);
    }
    lua_pushnumber(L, h);
    return 1;
}

// --- Helios Engine 3.2 Sky Sanctuary Parkour / Builder / Save / UDP Multiplayer ---

int l_spawnBlock(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const char* name = luaL_checkstring(L, 1);
    const char* mesh = luaL_optstring(L, 2, "Cube");
    const char* mat  = luaL_optstring(L, 3, "CarvedMarble");
    const float x  = static_cast<float>(luaL_optnumber(L, 4, 0.0));
    const float y  = static_cast<float>(luaL_optnumber(L, 5, 0.0));
    const float z  = static_cast<float>(luaL_optnumber(L, 6, 0.0));
    const float sx = static_cast<float>(luaL_optnumber(L, 7, 1.0));
    const float sy = static_cast<float>(luaL_optnumber(L, 8, 1.0));
    const float sz = static_cast<float>(luaL_optnumber(L, 9, 1.0));
    const bool solid = lua_isnoneornil(L, 10) ? true : (lua_toboolean(L, 10) != 0);
    EntityId id = kInvalidEntity;
    if (ctx && ctx->bridge && ctx->bridge->spawnColliderEntity) {
        id = ctx->bridge->spawnColliderEntity(
            name ? name : "CustomBlock",
            mesh ? mesh : "Cube",
            mat ? mat : "",
            {x, y, z},
            {sx, sy, sz},
            solid);
    }
    lua_pushinteger(L, static_cast<int>(id));
    return 1;
}

int l_readGameFile(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const char* rel = luaL_checkstring(L, 1);
    if (ctx && ctx->bridge && ctx->bridge->readGameFile && rel) {
        const std::string data = ctx->bridge->readGameFile(rel);
        if (!data.empty()) {
            lua_pushlstring(L, data.data(), data.size());
            return 1;
        }
    }
    lua_pushnil(L);
    return 1;
}

int l_writeGameFile(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const char* rel = luaL_checkstring(L, 1);
    size_t len = 0;
    const char* content = luaL_checklstring(L, 2, &len);
    bool ok = false;
    if (ctx && ctx->bridge && ctx->bridge->writeGameFile && rel && content) {
        ok = ctx->bridge->writeGameFile(rel, std::string(content, len));
    }
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

int l_netHost(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const int port = static_cast<int>(luaL_optinteger(L, 1, 7777));
    bool ok = false;
    if (ctx && ctx->bridge && ctx->bridge->netHost) ok = ctx->bridge->netHost(port);
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

int l_netJoin(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const char* host = luaL_optstring(L, 1, "127.0.0.1");
    const int port = static_cast<int>(luaL_optinteger(L, 2, 7777));
    bool ok = false;
    if (ctx && ctx->bridge && ctx->bridge->netJoin && host) ok = ctx->bridge->netJoin(host, port);
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

int l_netClose(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    if (ctx && ctx->bridge && ctx->bridge->netClose) ctx->bridge->netClose();
    return 0;
}

int l_netSend(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    size_t len = 0;
    const char* msg = luaL_checklstring(L, 1, &len);
    bool ok = false;
    if (ctx && ctx->bridge && ctx->bridge->netSend && msg) {
        ok = ctx->bridge->netSend(std::string(msg, len));
    }
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

int l_netPoll(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    lua_newtable(L);
    if (ctx && ctx->bridge) {
        if (ctx->bridge->netPollEx) {
            const auto pkts = ctx->bridge->netPollEx();
            for (size_t i = 0; i < pkts.size(); ++i) {
                lua_newtable(L);
                lua_pushlstring(L, pkts[i].data.data(), pkts[i].data.size());
                lua_setfield(L, -2, "data");
                lua_pushlstring(L, pkts[i].from.data(), pkts[i].from.size());
                lua_setfield(L, -2, "from");
                lua_pushinteger(L, pkts[i].peerId);
                lua_setfield(L, -2, "peerId");
                lua_rawseti(L, -2, static_cast<int>(i + 1));
            }
        } else if (ctx->bridge->netPoll) {
            const auto pkts = ctx->bridge->netPoll();
            for (size_t i = 0; i < pkts.size(); ++i) {
                lua_newtable(L);
                lua_pushlstring(L, pkts[i].first.data(), pkts[i].first.size());
                lua_setfield(L, -2, "data");
                lua_pushlstring(L, pkts[i].second.data(), pkts[i].second.size());
                lua_setfield(L, -2, "from");
                lua_pushinteger(L, 0);
                lua_setfield(L, -2, "peerId");
                lua_rawseti(L, -2, static_cast<int>(i + 1));
            }
        }
    }
    return 1;
}

int l_netSendTo(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const int peerId = static_cast<int>(luaL_checkinteger(L, 1));
    size_t len = 0;
    const char* msg = luaL_checklstring(L, 2, &len);
    bool ok = false;
    if (ctx && ctx->bridge && ctx->bridge->netSendTo && msg) {
        ok = ctx->bridge->netSendTo(peerId, std::string(msg, len));
    }
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

int l_netGetStats(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    ScriptBridgeCallbacks::NetStatsInfo st{};
    if (ctx && ctx->bridge && ctx->bridge->netGetStats) {
        st = ctx->bridge->netGetStats();
    }
    lua_newtable(L);
    lua_pushboolean(L, st.hosting ? 1 : 0);
    lua_setfield(L, -2, "hosting");
    lua_pushboolean(L, st.connected ? 1 : 0);
    lua_setfield(L, -2, "connected");
    lua_pushinteger(L, st.peerCount);
    lua_setfield(L, -2, "peerCount");
    lua_pushnumber(L, st.pingMs);
    lua_setfield(L, -2, "pingMs");
    lua_pushnumber(L, static_cast<double>(st.txPackets));
    lua_setfield(L, -2, "txPackets");
    lua_pushnumber(L, static_cast<double>(st.rxPackets));
    lua_setfield(L, -2, "rxPackets");
    lua_pushnumber(L, static_cast<double>(st.txBytes));
    lua_setfield(L, -2, "txBytes");
    lua_pushnumber(L, static_cast<double>(st.rxBytes));
    lua_setfield(L, -2, "rxBytes");
    return 1;
}

int l_netGetPeers(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    lua_newtable(L);
    if (ctx && ctx->bridge && ctx->bridge->netGetPeers) {
        const auto peers = ctx->bridge->netGetPeers();
        for (size_t i = 0; i < peers.size(); ++i) {
            lua_newtable(L);
            lua_pushinteger(L, peers[i].id);
            lua_setfield(L, -2, "id");
            lua_pushlstring(L, peers[i].addr.data(), peers[i].addr.size());
            lua_setfield(L, -2, "addr");
            lua_pushnumber(L, peers[i].ageSec);
            lua_setfield(L, -2, "ageSec");
            lua_rawseti(L, -2, static_cast<int>(i + 1));
        }
    }
    return 1;
}

int l_isPlayerGrounded(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const bool grounded = (ctx && ctx->bridge && ctx->bridge->isPlayerGrounded)
        ? ctx->bridge->isPlayerGrounded() : false;
    lua_pushboolean(L, grounded ? 1 : 0);
    return 1;
}

int l_setGravity(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const float gx = static_cast<float>(luaL_checknumber(L, 1));
    const float gy = static_cast<float>(luaL_checknumber(L, 2));
    const float gz = static_cast<float>(luaL_checknumber(L, 3));
    if (ctx && ctx->bridge && ctx->bridge->setGravity) {
        ctx->bridge->setGravity(glm::vec3(gx, gy, gz));
    }
    return 0;
}

int l_overlapSphere(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const glm::vec3 center(
        static_cast<float>(luaL_checknumber(L, 1)),
        static_cast<float>(luaL_checknumber(L, 2)),
        static_cast<float>(luaL_checknumber(L, 3)));
    const float radius = std::max(0.0f, static_cast<float>(luaL_checknumber(L, 4)));
    const float rSq = radius * radius;
    lua_newtable(L);
    if (ctx && ctx->registry) {
        int idx = 1;
        ctx->registry->each<TransformComponent>([&](EntityId id, const TransformComponent& tf) {
            const glm::vec3 d = tf.worldPosition() - center;
            if (glm::dot(d, d) <= rSq) {
                lua_pushinteger(L, static_cast<int>(id));
                lua_rawseti(L, -2, idx++);
            }
        });
    }
    return 1;
}

int l_spawnDynamicBox(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const char* name = luaL_checkstring(L, 1);
    const char* mesh = luaL_checkstring(L, 2);
    const char* mat  = luaL_checkstring(L, 3);
    const float x = static_cast<float>(luaL_checknumber(L, 4));
    const float y = static_cast<float>(luaL_checknumber(L, 5));
    const float z = static_cast<float>(luaL_checknumber(L, 6));
    const float sx = static_cast<float>(luaL_optnumber(L, 7, 1.0));
    const float sy = static_cast<float>(luaL_optnumber(L, 8, 1.0));
    const float sz = static_cast<float>(luaL_optnumber(L, 9, 1.0));
    const float mass = static_cast<float>(luaL_optnumber(L, 10, 5.0));
    EntityId id = kInvalidEntity;
    if (ctx && ctx->bridge && ctx->bridge->spawnDynamicBox) {
        id = ctx->bridge->spawnDynamicBox(name ? name : "DynBox", mesh ? mesh : "Cube", mat ? mat : "CedarWood",
                                          glm::vec3(x, y, z), glm::vec3(sx, sy, sz), mass);
    }
    lua_pushinteger(L, static_cast<int>(id));
    return 1;
}

int l_setVehicleInput(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const EntityId id = static_cast<EntityId>(luaL_checkinteger(L, 1));
    const float throttle = static_cast<float>(luaL_optnumber(L, 2, 0.0));
    const float steer = static_cast<float>(luaL_optnumber(L, 3, 0.0));
    const float brake = static_cast<float>(luaL_optnumber(L, 4, 0.0));
    const float handbrake = static_cast<float>(luaL_optnumber(L, 5, 0.0));
    if (ctx && ctx->bridge && ctx->bridge->setVehicleInput) {
        ctx->bridge->setVehicleInput(id, throttle, steer, brake, handbrake);
    }
    return 0;
}

int l_getVehicleSpeed(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const EntityId id = static_cast<EntityId>(luaL_checkinteger(L, 1));
    float spd = 0.0f;
    if (ctx && ctx->bridge && ctx->bridge->getVehicleSpeed) spd = ctx->bridge->getVehicleSpeed(id);
    lua_pushnumber(L, spd);
    return 1;
}

int l_getVehicleRpm(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const EntityId id = static_cast<EntityId>(luaL_checkinteger(L, 1));
    float rpm = 0.0f;
    if (ctx && ctx->bridge && ctx->bridge->getVehicleRpm) rpm = ctx->bridge->getVehicleRpm(id);
    lua_pushnumber(L, rpm);
    return 1;
}

int l_getWorldOriginOffset(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    glm::vec3 off(0.0f);
    if (ctx && ctx->bridge && ctx->bridge->getWorldOriginOffset) off = ctx->bridge->getWorldOriginOffset();
    lua_pushnumber(L, off.x);
    lua_pushnumber(L, off.y);
    lua_pushnumber(L, off.z);
    return 3;
}

int l_setQualityPreset(lua_State* L) {
    auto* ctx = getCtx<LuaCtx>(L);
    const int p = static_cast<int>(luaL_checkinteger(L, 1));
    if (ctx && ctx->bridge && ctx->bridge->setQualityPreset) ctx->bridge->setQualityPreset(p);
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
    // v3.1 Apex City / FPS / Vehicle bindings
    {"wasKeyPressed", l_wasKeyPressed},
    {"isMouseDown", l_isMouseDown},
    {"wasMousePressed", l_wasMousePressed},
    {"getCameraPos", l_getCameraPos},
    {"getCameraForward", l_getCameraForward},
    {"getCameraYawPitch", l_getCameraYawPitch},
    {"setPlayerControlEnabled", l_setPlayerControlEnabled},
    {"suppressDefaultLmb", l_suppressDefaultLmb},
    {"setCameraOverride", l_setCameraOverride},
    {"setEntityTint", l_setEntityTint},
    {"setEntityVisible", l_setEntityVisible},
    {"getTerrainHeight", l_getTerrainHeight},
    // v3.2 Sky Sanctuary Parkour / Builder / Save / UDP Multiplayer
    {"spawnBlock", l_spawnBlock},
    {"readGameFile", l_readGameFile},
    {"writeGameFile", l_writeGameFile},
    {"netHost", l_netHost},
    {"netJoin", l_netJoin},
    {"netClose", l_netClose},
    {"netSend", l_netSend},
    {"netBroadcast", l_netSend},
    {"netSendTo", l_netSendTo},
    {"netPoll", l_netPoll},
    {"netGetStats", l_netGetStats},
    {"netGetPeers", l_netGetPeers},
    // v3.3 Physics polish
    {"isPlayerGrounded", l_isPlayerGrounded},
    {"setGravity", l_setGravity},
    {"overlapSphere", l_overlapSphere},
    {"spawnDynamicBox", l_spawnDynamicBox},
    {"setVehicleInput", l_setVehicleInput},
    {"getVehicleSpeed", l_getVehicleSpeed},
    {"getVehicleRpm", l_getVehicleRpm},
    {"getWorldOriginOffset", l_getWorldOriginOffset},
    {"setQualityPreset", l_setQualityPreset},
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

    lua_Callbacks* cb = lua_callbacks(L_);
    cb->userdata = this;
    cb->debugbreak = &ScriptingSystem::onDebugBreak;
    cb->debugstep = &ScriptingSystem::onDebugStep;
    // The interrupt hook adds per-loop overhead, so it is only installed
    // while a pause request is outstanding (see debugPause()).
    cb->interrupt = nullptr;

    initialized_ = true;
    HELIOS_INFO("Luau", "Luau scripting VM initialized (sandboxed, v3 API + hot-reload + debugger).");
    return true;
}

void ScriptingSystem::shutdown() {
    if (!initialized_) return;
    abortDebugPause();
    resetFrameWork();
    if (L_) {
        for (auto& tm : timers_) {
            if (tm.funcRef >= 0 && tm.thread) lua_unref(tm.thread, tm.funcRef);
        }
        for (auto& tm : dueTimers_) {
            if (tm.funcRef >= 0 && tm.thread) lua_unref(tm.thread, tm.funcRef);
        }
    }
    timers_.clear();
    dueTimers_.clear();
    collisions_.clear();
    for (auto& [id, inst] : instances_) releaseInstance(inst);
    instances_.clear();
    if (L_) {
        lua_close(L_);
        L_ = nullptr;
    }
    breakpoints_.clear();
    errors_.clear();
    pausedState_ = {};
    breakpointHits_ = 0;
    initialized_ = false;
}

void ScriptingSystem::releaseInstance(ScriptInstance& inst) {
    if (L_) {
        for (auto it = timers_.begin(); it != timers_.end();) {
            if (it->thread == inst.thread) {
                if (it->funcRef >= 0) lua_unref(it->thread, it->funcRef);
                it = timers_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = dueTimers_.begin(); it != dueTimers_.end();) {
            if (it->thread == inst.thread) {
                if (it->funcRef >= 0) lua_unref(it->thread, it->funcRef);
                it = dueTimers_.erase(it);
            } else {
                ++it;
            }
        }
        if (inst.chunkRef >= 0) lua_unref(L_, inst.chunkRef);
        if (inst.threadRef >= 0) lua_unref(L_, inst.threadRef);
    }
    inst.chunkRef = -1;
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
    fs::path exeDir;
#ifdef _WIN32
    char exeBuf[MAX_PATH]{};
    const DWORD n = GetModuleFileNameA(nullptr, exeBuf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) exeDir = fs::path(exeBuf).parent_path();
#endif
    const fs::path candidates[] = {
        p,
        exeDir.empty() ? p : (exeDir / p),
        exeDir.empty() ? p : (exeDir / "assets/scripts" / p.filename()),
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

std::string ScriptingSystem::sourceToScriptPath(const std::string& source) const {
    std::string s = source;
    if (!s.empty() && (s.front() == '@' || s.front() == '=')) s.erase(s.begin());
    for (char& c : s) {
        if (c == '\\') c = '/';
    }
    for (const auto& [id, inst] : instances_) {
        std::string resolved = inst.resolvedPath;
        for (char& c : resolved) {
            if (c == '\\') c = '/';
        }
        std::string scriptPath = inst.scriptPath;
        for (char& c : scriptPath) {
            if (c == '\\') c = '/';
        }
        if (s == resolved || s == scriptPath) return scriptPath;
    }
    return s;
}

bool ScriptingSystem::breakpointMatches(const std::string& bpScript, const std::string& scriptPath, const std::string& resolvedPath) const {
    auto norm = [](std::string s) {
        for (char& c : s) {
            if (c == '\\') c = '/';
        }
        return s;
    };
    const std::string bp = norm(bpScript);
    const std::string sp = norm(scriptPath);
    const std::string rp = norm(resolvedPath);
    if (bp == sp || bp == rp) return true;
    // Allow matching by file name for convenience when scripts live in subfolders.
    auto base = [](const std::string& p) {
        const size_t slash = p.find_last_of('/');
        return slash == std::string::npos ? p : p.substr(slash + 1);
    };
    return !bp.empty() && bp.find('/') == std::string::npos && (bp == base(sp) || bp == base(rp));
}

bool ScriptingSystem::breakpointEnabledAt(const std::string& script, const std::string& resolvedPath, int line) const {
    for (const auto& bp : breakpoints_) {
        if (bp.enabled && bp.line == line && breakpointMatches(bp.script, script, resolvedPath)) return true;
    }
    return false;
}

int ScriptingSystem::applyBreakpointToInstance(const ScriptInstance& inst, int line, bool enabled) {
    if (!L_ || inst.chunkRef < 0) return -1;
    lua_getref(L_, inst.chunkRef);
    const int target = lua_breakpoint(L_, -1, line, enabled ? 1 : 0);
    lua_pop(L_, 1);
    return target;
}

void ScriptingSystem::recordCompileError(EntityId entity, ScriptComponent* sc, const std::string& scriptPath,
    const std::string& function, const std::string& rawError) {
    if (sc) {
        sc->errorState = true;
        sc->lastError = rawError;
    }
    ScriptDebugError err = parseErrorLocation(rawError, function, entity);
    err.script = sourceToScriptPath(err.script);
    if (err.script.empty()) err.script = scriptPath;
    errors_.push_back(std::move(err));
    if (errors_.size() > 100) errors_.erase(errors_.begin());
}

void ScriptingSystem::recordCallError(const PendingCall& call, const std::string& rawError, bool markComponentFailed) {
    auto instIt = instances_.find(call.entity);
    std::string scriptPath;
    if (instIt != instances_.end()) {
        scriptPath = instIt->second.scriptPath;
        if (markComponentFailed) instIt->second.failed = true;
    }
    if (markComponentFailed && ctx_.registry && ctx_.registry->isAlive(call.entity)) {
        if (auto* comp = ctx_.registry->tryGet<ScriptComponent>(call.entity)) {
            comp->errorState = true;
            comp->lastError = rawError;
        }
    }

    ScriptDebugError err = parseErrorLocation(rawError, call.function, call.entity);
    err.script = sourceToScriptPath(err.script);
    if (err.script.empty()) err.script = scriptPath;
    errors_.push_back(std::move(err));
    if (errors_.size() > 100) errors_.erase(errors_.begin());

    switch (call.kind) {
        case CallKind::Chunk:
            HELIOS_ERROR("Luau", "Init error on entity {} ({}): {}", call.entity, scriptPath, rawError);
            break;
        case CallKind::OnStart:
            HELIOS_ERROR("Luau", "onStart error on entity {} ({}): {}", call.entity, scriptPath, rawError);
            break;
        case CallKind::OnUpdate:
            HELIOS_ERROR("Luau", "onUpdate error on entity {} ({}): {}", call.entity, scriptPath, rawError);
            break;
        case CallKind::OnCollision:
            HELIOS_ERROR("Luau", "onCollision error on entity {}: {}", call.entity, rawError);
            break;
        case CallKind::Timer:
            HELIOS_ERROR("Luau", "after() timer error on entity {}: {}", call.entity, rawError);
            break;
        default:
            HELIOS_ERROR("Luau", "Script error on entity {}: {}", call.entity, rawError);
            break;
    }
}

bool ScriptingSystem::compileAndLoad(EntityId entity, ScriptComponent& sc, ScriptInstance& inst) {
    releaseInstance(inst);
    inst.scriptPath = sc.scriptPath;
    inst.resolvedPath = resolveScriptPath(sc.scriptPath);

    std::string source;
    if (!readTextFile(inst.resolvedPath, source)) {
        const std::string err = "Script file not found: " + sc.scriptPath;
        recordCompileError(entity, &sc, sc.scriptPath, "load", err);
        inst.failed = true;
        HELIOS_ERROR("Luau", "Entity {} ({}): {}", entity, sc.scriptPath, err);
        return false;
    }
    std::error_code ec;
    inst.lastWriteTime = std::filesystem::last_write_time(inst.resolvedPath, ec);

    size_t bytecodeSize = 0;
    lua_CompileOptions options{};
    options.optimizationLevel = 1;
    options.debugLevel = 2; // line info + local/upvalue names for the debugger
    options.typeInfoLevel = 0;
    options.coverageLevel = 0;
    char* bytecode = luau_compile(source.data(), source.size(), &options, &bytecodeSize);
    if (!bytecode) {
        const std::string err = "luau_compile returned null bytecode";
        recordCompileError(entity, &sc, sc.scriptPath, "load", err);
        inst.failed = true;
        HELIOS_ERROR("Luau", "Entity {} ({}): {}", entity, sc.scriptPath, err);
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
        const std::string raw = err ? err : "Unknown Luau load error";
        recordCompileError(entity, &sc, sc.scriptPath, "load", raw);
        lua_pop(T, 1);
        inst.failed = true;
        HELIOS_ERROR("Luau", "Compile/load error on entity {} ({}): {}", entity, sc.scriptPath, raw);
        return false;
    }

    // Keep the main chunk closure alive so breakpoints can be toggled while running.
    inst.chunkRef = lua_ref(T, -1);

    // Install any breakpoints that already target this script. The chunk is
    // left on the thread stack and resumed by update() on the first frame.
    for (auto& bp : breakpoints_) {
        if (!bp.enabled || !breakpointMatches(bp.script, inst.scriptPath, inst.resolvedPath)) continue;
        const int target = lua_breakpoint(T, -1, bp.line, 1);
        if (target != -1) bp.verified = true;
    }

    sc.errorState = false;
    sc.lastError.clear();
    inst.failed = false;
    inst.started = false;
    return true;
}

void ScriptingSystem::reloadScript(const std::string& path) {
    abortDebugPause();
    resetFrameWork();
    for (auto& [entity, inst] : instances_) {
        if (inst.scriptPath == path || inst.resolvedPath == path) {
            inst.lastWriteTime = std::filesystem::file_time_type{};
            releaseInstance(inst);
        }
    }
}

void ScriptingSystem::reloadAll() {
    abortDebugPause();
    resetFrameWork();
    for (auto& [entity, inst] : instances_) {
        releaseInstance(inst);
        inst.lastWriteTime = std::filesystem::file_time_type{};
    }
    instances_.clear();
    timers_.clear();
    collisions_.clear();
    HELIOS_INFO("Luau", "All Luau scripts queued for reload.");
}

void ScriptingSystem::handleDebugBreak(lua_State* L, lua_Debug* /*ar*/) {
    if (!initialized_ || L != executingThread_) return;
    if (debugPaused_) return;

    if (suppressBreakOnce_) {
        // Resuming re-executes the LOP_BREAK instruction once; let the
        // original opcode run instead of immediately breaking again.
        suppressBreakOnce_ = false;
        return;
    }
    if (!lua_isyieldable(L)) return;

    lastBreakKind_ = BreakKind::Breakpoint;
    ++breakpointHits_;
    pausedState_.pausedEntity = pendingCall_.entity;
    // Snapshot while still inside the VM hook: luau_callhook temporarily
    // advances savedpc so lua_getinfo/lua_getlocal see the exact paused
    // instruction (line and active local range) that ar->currentline reports.
    snapshotPausedState(L);
    lua_break(L);
}

void ScriptingSystem::handleDebugStep(lua_State* L, lua_Debug* ar) {
    if (!initialized_ || L != executingThread_) return;
    if (debugPaused_ || stepMode_ == StepMode::None) return;

    if (suppressStepOnce_) {
        // Resuming a step break re-enters the hook for the same instruction.
        suppressStepOnce_ = false;
        return;
    }
    if (!lua_isyieldable(L)) return;

    const int line = ar ? ar->currentline : 0;
    const int depth = lua_stackdepth(L);
    bool accept = breakOnNextStep_;
    if (!accept) {
        switch (stepMode_) {
            case StepMode::Into:
                accept = (line != stepLine_) || (depth != stepDepth_);
                break;
            case StepMode::Over:
                accept = (depth < stepDepth_) || (depth == stepDepth_ && line != stepLine_);
                break;
            case StepMode::Out:
                accept = (depth < stepDepth_);
                break;
            default:
                accept = true;
                break;
        }
    }
    if (!accept) return;

    breakOnNextStep_ = false;
    lastBreakKind_ = BreakKind::Step;
    pausedState_.pausedEntity = pendingCall_.entity;
    snapshotPausedState(L);
    lua_break(L);
}

void ScriptingSystem::handleInterrupt(lua_State* L) {
    if (!initialized_ || !pauseRequested_ || debugPaused_) return;
    if (L != executingThread_) return;
    if (!lua_isyieldable(L)) return;

    pauseRequested_ = false;
    if (L_ && lua_callbacks(L_)) lua_callbacks(L_)->interrupt = nullptr;
    lastBreakKind_ = BreakKind::Pause;
    pausedState_.statusText = "Paused";
    pausedState_.pausedEntity = pendingCall_.entity;
    // The VM increments savedpc before calling interrupt, so debug info here
    // describes the instruction that is about to execute.
    snapshotPausedState(L);
    lua_break(L);
}

void ScriptingSystem::onDebugBreak(lua_State* L, lua_Debug* ar) {
    void* ud = lua_callbacks(L)->userdata;
    if (auto* self = static_cast<ScriptingSystem*>(ud)) self->handleDebugBreak(L, ar);
}

void ScriptingSystem::onDebugStep(lua_State* L, lua_Debug* ar) {
    void* ud = lua_callbacks(L)->userdata;
    if (auto* self = static_cast<ScriptingSystem*>(ud)) self->handleDebugStep(L, ar);
}

void ScriptingSystem::onInterrupt(lua_State* L, int gc) {
    if (gc >= 0) return;
    void* ud = lua_callbacks(L)->userdata;
    if (auto* self = static_cast<ScriptingSystem*>(ud)) self->handleInterrupt(L);
}

void ScriptingSystem::clearPausedSnapshot() {
    pausedState_.paused = false;
    pausedState_.pausedEntity = kInvalidEntity;
    pausedState_.pausedScript.clear();
    pausedState_.pausedFunction.clear();
    pausedState_.pausedLine = 0;
    pausedState_.callStack.clear();
}

void ScriptingSystem::snapshotPausedState(lua_State* T) {
    auto state = pausedState_; // preserve breakpoints/requests/errors; runtime fields are overwritten below
    state.callStack.clear();
    state.paused = true;
    state.pausedEntity = pendingCall_.entity;
    state.breakpointHits = breakpointHits_;

    const int depth = lua_stackdepth(T);
    state.callStack.reserve(static_cast<size_t>(std::clamp(depth, 0, 64)));

    for (int level = 0; level < depth && level < 64; ++level) {
        lua_Debug ar{};
        lua_getinfo(T, level, "nsl", &ar);

        ScriptDebugFrame frame;
        frame.level = level;
        frame.line = ar.currentline;
        frame.isNative = (ar.what && std::strcmp(ar.what, "C") == 0);
        const bool isBottomFrame = (level == depth - 1);
        frame.function = ar.name ? ar.name
            : (isBottomFrame && !pendingCall_.function.empty() ? pendingCall_.function.c_str()
               : (ar.what ? ar.what : "?"));
        frame.script = frame.isNative ? std::string{} : sourceToScriptPath(ar.source ? ar.source : "");

        if (!frame.isNative) {
            lua_Debug arA{};
            int nparams = 0;
            if (lua_getinfo(T, level, "a", &arA)) {
                nparams = std::min<int>(arA.nparams, 32);
            }

            // lua_getlocal enumerates named parameters first (with their
            // source names) followed by active locals, so no separate
            // lua_getargument pass is needed (and would duplicate params).
            for (int i = 1; i <= 64; ++i) {
                const char* localName = lua_getlocal(T, level, i);
                if (!localName) break;
                ScriptDebugValue val;
                val.name = localName;
                const int t = lua_type(T, -1);
                const char* tn = lua_typename(T, t);
                val.type = tn ? tn : "value";
                val.value = formatLuaValue(T, -1);
                val.isArgument = (i <= nparams);
                frame.locals.push_back(std::move(val));
                lua_pop(T, 1);
            }

            lua_Debug arF{};
            lua_getinfo(T, level, "f", &arF);
            if (lua_isfunction(T, -1)) {
                for (int i = 1; i <= 32; ++i) {
                    const char* upName = lua_getupvalue(T, -1, i);
                    if (!upName) break;
                    ScriptDebugValue val;
                    val.name = upName;
                    const int t = lua_type(T, -1);
                    const char* tn = lua_typename(T, t);
                    val.type = tn ? tn : "value";
                    val.value = formatLuaValue(T, -1);
                    frame.upvalues.push_back(std::move(val));
                    lua_pop(T, 1);
                }
            }
            lua_pop(T, 1); // function
        }

        state.callStack.push_back(std::move(frame));
    }

    if (!state.callStack.empty()) {
        const ScriptDebugFrame& top = state.callStack.front();
        state.pausedLine = top.line;
        state.pausedFunction = top.function;
        if (!top.script.empty()) state.pausedScript = top.script;
    }
    if (state.pausedScript.empty()) {
        if (auto it = instances_.find(pendingCall_.entity); it != instances_.end()) {
            state.pausedScript = it->second.scriptPath;
        }
    }
    switch (lastBreakKind_) {
        case BreakKind::Breakpoint: state.statusText = "Paused on breakpoint"; break;
        case BreakKind::Step: state.statusText = "Paused (step)"; break;
        case BreakKind::Pause: state.statusText = "Paused"; break;
        default: state.statusText = "Paused"; break;
    }

    pausedState_ = std::move(state);
}

void ScriptingSystem::prepareResumeAction(lua_State* T, DebugAction action) {
    // lua_getinfo on a suspended thread reports the previously executed
    // instruction (savedpc points at the pending instruction), so use the
    // paused location captured inside the hook instead.
    const int curLine = pausedState_.pausedLine;
    const int curDepth = lua_stackdepth(T);

    suppressStepOnce_ = false;
    breakOnNextStep_ = false;
    suppressBreakOnce_ = false;
    if (lastBreakKind_ == BreakKind::Breakpoint) {
        std::string resolved;
        if (auto it = instances_.find(pendingCall_.entity); it != instances_.end()) {
            resolved = it->second.resolvedPath;
        }
        suppressBreakOnce_ = breakpointEnabledAt(pausedState_.pausedScript, resolved, pausedState_.pausedLine);
    }

    switch (action) {
        case DebugAction::Continue:
            stepMode_ = StepMode::None;
            lua_singlestep(T, 0);
            pausedState_.statusText = "Running";
            break;
        case DebugAction::StepInto:
        case DebugAction::StepOver:
        case DebugAction::StepOut:
            stepMode_ = (action == DebugAction::StepInto) ? StepMode::Into
                : (action == DebugAction::StepOver) ? StepMode::Over : StepMode::Out;
            stepDepth_ = curDepth;
            stepLine_ = curLine;
            suppressStepOnce_ = (lastBreakKind_ == BreakKind::Step);
            lua_singlestep(T, 1);
            pausedState_.statusText = "Stepping";
            break;
        default:
            stepMode_ = StepMode::None;
            lua_singlestep(T, 0);
            break;
    }
    lastBreakKind_ = BreakKind::None;
}

void ScriptingSystem::onCallFinished(const PendingCall& call) {
    switch (call.kind) {
        case CallKind::Chunk:
            if (phase_ == FramePhase::Scripts) entityStep_ = 1;
            break;
        case CallKind::OnStart:
            if (phase_ == FramePhase::Scripts) entityStep_ = 2;
            break;
        case CallKind::OnUpdate:
            if (phase_ == FramePhase::Scripts) {
                ++entityIndex_;
                entityStep_ = 0;
            }
            break;
        case CallKind::OnCollision:
            if (phase_ == FramePhase::Collisions) ++collisionIndex_;
            break;
        case CallKind::Timer:
            if (phase_ == FramePhase::Timers && timerIndex_ < dueTimers_.size()) {
                auto& tm = dueTimers_[timerIndex_];
                auto instItAfter = instances_.find(tm.entity);
                if (instItAfter != instances_.end() && instItAfter->second.thread == tm.thread && tm.thread && tm.funcRef >= 0) {
                    lua_unref(tm.thread, tm.funcRef);
                }
                ++timerIndex_;
            }
            break;
        default:
            break;
    }
}

int ScriptingSystem::handleResumeResult(lua_State* T, int status) {
    executingThread_ = nullptr;

    if (status == LUA_BREAK) {
        // Any pending pause request is satisfied by this break.
        pauseRequested_ = false;
        if (L_ && lua_callbacks(L_)) lua_callbacks(L_)->interrupt = nullptr;
        suppressStepOnce_ = false;
        debugPaused_ = true;
        debugThread_ = T;
        ctx_.currentEntity = pendingCall_.entity;
        // Snapshot was captured inside the VM hook while debug info was exact.
        return status;
    }

    if (status == LUA_OK) {
        lua_settop(T, 0);
        const PendingCall finished = pendingCall_;
        pendingCall_ = {};
        debugPaused_ = false;
        debugThread_ = nullptr;
        if (stepMode_ != StepMode::None) breakOnNextStep_ = true;
        clearPausedSnapshot();
        pausedState_.statusText = "Running";
        onCallFinished(finished);
        return status;
    }

    if (status == LUA_YIELD) {
        // Scripts cannot yield from the main callback thread; treat as an error.
        lua_resetthread(T);
        const PendingCall finished = pendingCall_;
        pendingCall_ = {};
        debugPaused_ = false;
        debugThread_ = nullptr;
        stepMode_ = StepMode::None;
        breakOnNextStep_ = false;
        clearPausedSnapshot();
        pausedState_.statusText = "Running";
        recordCallError(finished, "Script yielded unexpectedly", false);
        onCallFinished(finished);
        return LUA_ERRRUN;
    }

    std::string raw;
    if (lua_gettop(T) > 0) {
        size_t len = 0;
        if (const char* s = lua_tolstring(T, -1, &len)) {
            raw.assign(s, len);
        }
    }
    if (raw.empty()) raw = "Unknown Luau runtime error";

    lua_resetthread(T);
    const PendingCall finished = pendingCall_;
    pendingCall_ = {};
    debugPaused_ = false;
    debugThread_ = nullptr;
    stepMode_ = StepMode::None;
    breakOnNextStep_ = false;
    suppressStepOnce_ = false;
    suppressBreakOnce_ = false;
    clearPausedSnapshot();
    pausedState_.statusText = "Running";

    const bool markFailed = finished.kind == CallKind::Chunk || finished.kind == CallKind::OnStart ||
        finished.kind == CallKind::OnUpdate;
    recordCallError(finished, raw, markFailed);
    onCallFinished(finished);
    return status;
}

bool ScriptingSystem::runCall(lua_State* T, int nargs, const PendingCall& call) {
    pendingCall_ = call;
    executingThread_ = T;
    if (stepMode_ != StepMode::None) lua_singlestep(T, 1);
    const int status = lua_resume(T, nullptr, nargs);
    const int result = handleResumeResult(T, status);
    return result != LUA_BREAK;
}

void ScriptingSystem::resetFrameWork() {
    if (L_) {
        for (size_t i = timerIndex_; i < dueTimers_.size(); ++i) {
            auto& tm = dueTimers_[i];
            if (tm.thread && tm.funcRef >= 0) lua_unref(tm.thread, tm.funcRef);
        }
    }
    dueTimers_.clear();
    collisions_.clear();
    collisionCalls_.clear();
    activeEntities_.clear();
    phase_ = FramePhase::Idle;
    entityIndex_ = 0;
    entityStep_ = 0;
    collisionIndex_ = 0;
    timerIndex_ = 0;
}

void ScriptingSystem::abortDebugPause() {
    if (debugThread_) {
        lua_singlestep(debugThread_, 0);
        lua_State* T = debugThread_;
        const int st = lua_status(T);
        if (st == LUA_BREAK || st == LUA_YIELD) {
            if (pendingCall_.active && pendingCall_.kind == CallKind::Chunk) {
                if (auto it = instances_.find(pendingCall_.entity); it != instances_.end()) {
                    it->second.failed = true;
                }
            }
            lua_resetthread(T);
        }
    }
    if (L_ && lua_callbacks(L_)) lua_callbacks(L_)->interrupt = nullptr;
    executingThread_ = nullptr;
    debugThread_ = nullptr;
    debugPaused_ = false;
    pauseRequested_ = false;
    suppressBreakOnce_ = false;
    suppressStepOnce_ = false;
    breakOnNextStep_ = false;
    stepMode_ = StepMode::None;
    lastBreakKind_ = BreakKind::None;
    requestedAction_ = DebugAction::None;
    pendingCall_ = {};
    clearPausedSnapshot();
}

void ScriptingSystem::clearContext() {
    ctx_.registry = nullptr;
    ctx_.settings = nullptr;
    ctx_.audio = nullptr;
    ctx_.keyQuery = nullptr;
    ctx_.bridge = nullptr;
    ctx_.timers = nullptr;
    ctx_.currentEntity = kInvalidEntity;
}

void ScriptingSystem::debugSyncBreakpoints(const std::vector<ScriptBreakpoint>& desired) {
    syncBreakpointsInternal(desired);
}

void ScriptingSystem::syncBreakpointsInternal(const std::vector<ScriptBreakpoint>& desired) {
    if (!initialized_ || !L_) return;

    // Fast path: nothing changed (ignore verified flags).
    bool same = breakpoints_.size() == desired.size();
    if (same) {
        for (size_t i = 0; i < desired.size(); ++i) {
            if (breakpoints_[i].script != desired[i].script ||
                breakpoints_[i].line != desired[i].line ||
                breakpoints_[i].enabled != desired[i].enabled) {
                same = false;
                break;
            }
        }
    }
    if (same) return;

    // Remove every previously installed breakpoint from all loaded scripts.
    for (const auto& oldBp : breakpoints_) {
        for (auto& [entity, inst] : instances_) {
            if (inst.chunkRef < 0) continue;
            if (!breakpointMatches(oldBp.script, inst.scriptPath, inst.resolvedPath)) continue;
            applyBreakpointToInstance(inst, oldBp.line, false);
        }
    }

    std::vector<ScriptBreakpoint> next = desired;
    for (auto& bp : next) bp.verified = false;

    for (auto& bp : next) {
        if (!bp.enabled) continue;
        for (auto& [entity, inst] : instances_) {
            if (inst.chunkRef < 0) continue;
            if (!breakpointMatches(bp.script, inst.scriptPath, inst.resolvedPath)) continue;
            const int target = applyBreakpointToInstance(inst, bp.line, true);
            if (target != -1) bp.verified = true;
        }
    }
    breakpoints_ = std::move(next);
}

void ScriptingSystem::debugPause() {
    if (!initialized_) return;
    if (debugPaused_) return;
    pauseRequested_ = true;
    if (L_ && lua_callbacks(L_)) lua_callbacks(L_)->interrupt = &ScriptingSystem::onInterrupt;
    pausedState_.statusText = "Pause requested";
}

void ScriptingSystem::debugContinue() {
    if (!initialized_) return;
    if (debugPaused_) requestedAction_ = DebugAction::Continue;
}

void ScriptingSystem::debugStepInto() {
    if (!initialized_) return;
    if (debugPaused_) requestedAction_ = DebugAction::StepInto;
}

void ScriptingSystem::debugStepOver() {
    if (!initialized_) return;
    if (debugPaused_) requestedAction_ = DebugAction::StepOver;
}

void ScriptingSystem::debugStepOut() {
    if (!initialized_) return;
    if (debugPaused_) requestedAction_ = DebugAction::StepOut;
}

void ScriptingSystem::debugAbort() {
    abortDebugPause();
    resetFrameWork();
    pausedState_.statusText = initialized_ ? "Idle" : "Unavailable";
}

void ScriptingSystem::debugClearErrors() {
    errors_.clear();
    pausedState_.statusText = debugPaused_ ? pausedState_.statusText : "Running";
}

void ScriptingSystem::debugCopyState(ScriptDebuggerState& io) const {
    io.active = initialized_;
    io.paused = debugPaused_;
    io.pausedEntity = debugPaused_ ? pausedState_.pausedEntity : kInvalidEntity;
    io.pausedScript = debugPaused_ ? pausedState_.pausedScript : std::string{};
    io.pausedFunction = debugPaused_ ? pausedState_.pausedFunction : std::string{};
    io.pausedLine = debugPaused_ ? pausedState_.pausedLine : 0;
    io.breakpointHits = breakpointHits_;
    io.callStack = debugPaused_ ? pausedState_.callStack : std::vector<ScriptDebugFrame>{};
    io.errors = errors_;

    if (debugPaused_) {
        io.statusText = pausedState_.statusText.empty() ? "Paused" : pausedState_.statusText;
    } else if (pauseRequested_) {
        io.statusText = "Pause requested";
    } else if (!initialized_) {
        io.statusText = "Unavailable";
    } else {
        io.statusText = pausedState_.statusText.empty() ? "Running" : pausedState_.statusText;
    }

    // Refresh the verified status of breakpoints edited in the UI without
    // touching the list itself (the UI owns breakpoint edits and requests).
    for (auto& ioBp : io.breakpoints) {
        for (const auto& bp : breakpoints_) {
            if (bp.script == ioBp.script && bp.line == ioBp.line && bp.enabled == ioBp.enabled) {
                ioBp.verified = bp.verified;
                break;
            }
        }
    }

    io.loadedScripts.clear();
    for (const auto& [entity, inst] : instances_) {
        if (inst.scriptPath.empty()) continue;
        if (std::find(io.loadedScripts.begin(), io.loadedScripts.end(), inst.scriptPath) == io.loadedScripts.end()) {
            io.loadedScripts.push_back(inst.scriptPath);
        }
    }
    std::sort(io.loadedScripts.begin(), io.loadedScripts.end());
}

void ScriptingSystem::update(
    Registry& registry,
    RenderSettings& settings,
    IAudioSystem* audio,
    float dt,
    float totalTime) {
    if (!initialized_ || !L_) return;

    if (debugPaused_ && requestedAction_ == DebugAction::None) {
        return;
    }

    ctx_.registry = &registry;
    ctx_.settings = &settings;
    ctx_.audio = audio;
    ctx_.keyQuery = &keyQuery_;
    ctx_.bridge = &bridge_;
    ctx_.timers = &timers_;
    ctx_.dt = frameDt_;
    ctx_.totalTime = frameTotalTime_;

    if (phase_ == FramePhase::Idle) {
        frameDt_ = dt;
        frameTotalTime_ = totalTime;
        ctx_.dt = dt;
        ctx_.totalTime = totalTime;

        hotReloadTimer_ += dt;
        frameCheckHotReload_ = (hotReloadTimer_ >= 0.35f);
        if (frameCheckHotReload_) hotReloadTimer_ = 0.0f;

        activeEntities_.clear();
        registry.each<ScriptComponent>([&](EntityId entity, ScriptComponent&) {
            activeEntities_.push_back(entity);
        });
        entityIndex_ = 0;
        entityStep_ = 0;
        collisionIndex_ = 0;
        timerIndex_ = 0;
        collisionCalls_.clear();
        dueTimers_.clear();
        phase_ = FramePhase::Scripts;
    }

    if (debugPaused_) {
        const DebugAction action = requestedAction_;
        if (action == DebugAction::None) {
            clearContext();
            return;        }
        requestedAction_ = DebugAction::None;
        lua_State* T = debugThread_;
        if (T && pendingCall_.active) {
            prepareResumeAction(T, action);
            debugPaused_ = false;
            executingThread_ = T;
            ctx_.currentEntity = pendingCall_.entity;
            const int status = lua_resume(T, nullptr, 0);
            const int result = handleResumeResult(T, status);
            if (result == LUA_BREAK) {
                clearContext();
                return;
            }
        } else {
            abortDebugPause();
            resetFrameWork();
        }
    }

    bool pausedOut = false;
    while (!pausedOut) {
        switch (phase_) {
            case FramePhase::Scripts: {
                while (entityIndex_ < activeEntities_.size()) {
                    const EntityId entity = activeEntities_[entityIndex_];
                    if (!registry.isAlive(entity)) {
                        ++entityIndex_;
                        entityStep_ = 0;
                        continue;
                    }
                    auto* sc = registry.tryGet<ScriptComponent>(entity);
                    if (!sc || !sc->enabled || sc->scriptPath.empty()) {
                        ++entityIndex_;
                        entityStep_ = 0;
                        continue;
                    }

                    if (entityStep_ == 0) {
                        auto& inst = instances_[entity];
                        const bool pathChanged = (inst.scriptPath != sc->scriptPath);
                        bool needsLoad = pathChanged || (!inst.failed && inst.thread == nullptr);
                        if (!needsLoad && frameCheckHotReload_ && !inst.resolvedPath.empty()) {
                            std::error_code ec;
                            const bool exists = std::filesystem::exists(inst.resolvedPath, ec);
                            if (exists && !ec) {
                                const auto wt = std::filesystem::last_write_time(inst.resolvedPath, ec);
                                if (!ec && wt != inst.lastWriteTime) {
                                    HELIOS_INFO("Luau", "Hot-reloading script '{}' for entity {}.", sc->scriptPath, entity);
                                    needsLoad = true;
                                }
                            }
                        }
                        if (needsLoad) {
                            if (!compileAndLoad(entity, *sc, inst)) {
                                ++entityIndex_;
                                entityStep_ = 0;
                                continue;
                            }
                            ctx_.currentEntity = entity;
                            const PendingCall call{true, CallKind::Chunk, entity, "chunk"};
                            if (!runCall(inst.thread, 0, call)) {
                                pausedOut = true;
                                break;
                            }
                            continue; // entityStep_ advanced by onCallFinished
                        }
                        entityStep_ = 1;
                        continue;
                    }

                    if (entityStep_ == 1) {
                        auto it = instances_.find(entity);
                        if (it == instances_.end() || it->second.failed || !it->second.thread) {
                            ++entityIndex_;
                            entityStep_ = 0;
                            continue;
                        }
                        auto& inst = it->second;
                        if (!inst.started) {
                            inst.started = true;
                            lua_State* T = inst.thread;
                            lua_getglobal(T, "onStart");
                            if (lua_isfunction(T, -1)) {
                                ctx_.currentEntity = entity;
                                lua_pushinteger(T, static_cast<int>(entity));
                                const PendingCall call{true, CallKind::OnStart, entity, "onStart"};
                                if (!runCall(T, 1, call)) {
                                    pausedOut = true;
                                    break;
                                }
                                continue; // entityStep_ advanced by onCallFinished
                            }
                            lua_pop(T, 1);
                        }
                        entityStep_ = 2;
                        continue;
                    }

                    if (entityStep_ == 2) {
                        auto it = instances_.find(entity);
                        if (it == instances_.end() || it->second.failed || !it->second.thread) {
                            ++entityIndex_;
                            entityStep_ = 0;
                            continue;
                        }
                        auto& inst = it->second;
                        lua_State* T = inst.thread;
                        lua_getglobal(T, "onUpdate");
                        if (lua_isfunction(T, -1)) {
                            ctx_.currentEntity = entity;
                            lua_pushinteger(T, static_cast<int>(entity));
                            lua_pushnumber(T, frameDt_);
                            const PendingCall call{true, CallKind::OnUpdate, entity, "onUpdate"};
                            if (!runCall(T, 2, call)) {
                                pausedOut = true;
                                break;
                            }
                            continue; // entityIndex_ advanced by onCallFinished
                        }
                        lua_pop(T, 1);
                        ++entityIndex_;
                        entityStep_ = 0;
                        continue;
                    }

                    ++entityIndex_;
                    entityStep_ = 0;
                }
                if (pausedOut) break;

                phase_ = FramePhase::Collisions;
                collisionIndex_ = 0;
                collisionCalls_.clear();
                if (!collisions_.empty()) {
                    std::vector<PendingCollision> local;
                    local.swap(collisions_);
                    collisionCalls_.reserve(local.size() * 2);
                    for (const auto& c : local) {
                        collisionCalls_.push_back(CollisionCall{c.a, c.b, c});
                        collisionCalls_.push_back(CollisionCall{c.b, c.a, c});
                    }
                }
                continue;
            }

            case FramePhase::Collisions: {
                while (collisionIndex_ < collisionCalls_.size()) {
                    const CollisionCall cc = collisionCalls_[collisionIndex_];
                    auto it = instances_.find(cc.self);
                    if (it == instances_.end() || it->second.failed || !it->second.thread || !registry.isAlive(cc.self)) {
                        ++collisionIndex_;
                        continue;
                    }
                    lua_State* T = it->second.thread;
                    lua_getglobal(T, "onCollision");
                    if (lua_isfunction(T, -1)) {
                        ctx_.currentEntity = cc.self;
                        lua_pushinteger(T, static_cast<int>(cc.self));
                        lua_pushinteger(T, static_cast<int>(cc.other));
                        lua_pushnumber(T, cc.collision.impactSpeed);
                        lua_pushnumber(T, cc.collision.pos.x);
                        lua_pushnumber(T, cc.collision.pos.y);
                        lua_pushnumber(T, cc.collision.pos.z);
                        const PendingCall call{true, CallKind::OnCollision, cc.self, "onCollision"};
                        if (!runCall(T, 6, call)) {
                            pausedOut = true;
                            break;
                        }
                        continue; // collisionIndex_ advanced by onCallFinished
                    }
                    lua_pop(T, 1);
                    ++collisionIndex_;
                }
                if (pausedOut) break;

                phase_ = FramePhase::Timers;
                timerIndex_ = 0;
                dueTimers_.clear();
                for (auto it = timers_.begin(); it != timers_.end();) {
                    it->remaining -= frameDt_;
                    if (it->remaining <= 0.0f) {
                        dueTimers_.push_back(*it);
                        it = timers_.erase(it);
                    } else {
                        ++it;
                    }
                }
                continue;
            }

            case FramePhase::Timers: {
                while (timerIndex_ < dueTimers_.size()) {
                    const PendingTimer tm = dueTimers_[timerIndex_];
                    // Re-verify the owning instance still exists and holds the same lua_State* thread
                    // (guards against UAF if an earlier callback destroyed the entity or triggered reloadAll).
                    auto instIt = instances_.find(tm.entity);
                    const bool threadAlive = (instIt != instances_.end() && instIt->second.thread == tm.thread && tm.thread != nullptr);
                    if (!threadAlive || tm.funcRef < 0) {
                        ++timerIndex_;
                        continue;
                    }
                    if (registry.isAlive(tm.entity)) {
                        ctx_.currentEntity = tm.entity;
                        lua_getref(tm.thread, tm.funcRef);
                        if (lua_isfunction(tm.thread, -1)) {
                            const PendingCall call{true, CallKind::Timer, tm.entity, "after"};
                            if (!runCall(tm.thread, 0, call)) {
                                pausedOut = true;
                                break;
                            }
                            continue; // timerIndex_ advanced and funcRef unreffed by onCallFinished
                        }
                        lua_pop(tm.thread, 1);
                    }
                    // Re-check threadAlive before lua_unref in case the callback itself called reloadAll/destroyEntity
                    auto instItAfter = instances_.find(tm.entity);
                    if (instItAfter != instances_.end() && instItAfter->second.thread == tm.thread && tm.thread) {
                        lua_unref(tm.thread, tm.funcRef);
                    }
                    ++timerIndex_;
                }
                dueTimers_.clear();
                if (pausedOut) break;

                phase_ = FramePhase::Cleanup;
                continue;
            }

            case FramePhase::Cleanup: {
                std::unordered_set<EntityId> active(activeEntities_.begin(), activeEntities_.end());
                for (auto it = instances_.begin(); it != instances_.end();) {
                    if (active.find(it->first) == active.end()) {
                        releaseInstance(it->second);
                        it = instances_.erase(it);
                    } else {
                        ++it;
                    }
                }
                activeEntities_.clear();
                collisionCalls_.clear();
                dueTimers_.clear();
                entityIndex_ = 0;
                entityStep_ = 0;
                collisionIndex_ = 0;
                timerIndex_ = 0;
                phase_ = FramePhase::Idle;
                pausedOut = true;
                break;
            }

            default:
                phase_ = FramePhase::Idle;
                pausedOut = true;
                break;
        }
    }

    clearContext();
}

} // namespace helios
