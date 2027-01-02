# Helios Engine — Luau Scripting API (`engine.*`)

Every script attached via `ScriptComponent` runs inside a sandboxed **Luau** VM with hot-reload and live breakpoint debugging.

## Lifecycle Callbacks

```lua
function onStart(entityId) end
function onUpdate(entityId, dt) end
function onCollision(entityId, otherId, x, y, z, impactSpeed) end
```

## Entities & Transforms

| Function | Description |
| :--- | :--- |
| `engine.findEntity(name)` | Returns `entityId` (or `nil`) matching `name`. Always nil-check! |
| `engine.getEntityName(id)` | Returns the entity name string. |
| `engine.getEntityPos(id)` / `setEntityPos(id, x, y, z)` | Read/write world position. |
| `engine.getEntityRot(id)` / `setEntityRot(id, rx, ry, rz)` | Read/write Euler rotation in radians. |
| `engine.getEntityScale(id)` / `setEntityScale(id, sx, sy, sz)` | Read/write local scale. |
| `engine.setEntityTint(id, r, g, b, a)` | Override `MeshRendererComponent.albedoTint`. |
| `engine.setEntityVisible(id, visible)` | Toggle mesh visibility. |
| `engine.spawnEntity(name, mesh, mat, x, y, z)` | Spawn a static visual entity. |
| `engine.spawnBlock(name, mesh, mat, x, y, z, sx, sy, sz, collider)` | Spawn a mesh with optional static Jolt box collider. |
| `engine.spawnDynamicBox(name, mesh, mat, x, y, z, sx, sy, sz, mass)` | Spawn a dynamic Jolt rigid-body box immediately during Play mode. |
| `engine.spawnPrefab(path, x, y, z)` | Instantiate a `.prefab.json` prefab. |
| `engine.destroyEntity(id)` | Destroy an entity and clean up its collider. |

## Physics & Queries

| Function | Description |
| :--- | :--- |
| `engine.raycast(ox, oy, oz, dx, dy, dz, maxDist)` | Returns `hit, entityId, hx, hy, hz, dist, nx, ny, nz`. |
| `engine.overlapSphere(x, y, z, radius)` | Returns an array of alive `entityId`s whose world origin lies inside `radius`. |
| `engine.isPlayerGrounded()` | Returns `true` if Jolt `CharacterVirtual` is grounded. |
| `engine.applyImpulse(id, ix, iy, iz)` | Apply a physics impulse to a dynamic rigid body. |
| `engine.setVelocity(id, vx, vy, vz)` / `getEntityVelocity(id)` | Set/get linear velocity. |
| `engine.setGravity(gx, gy, gz)` | Update world gravity live (default `0, -9.81, 0`). |
| `engine.getTerrainHeight(x, z)` | Sample heightfield terrain elevation. |

*Note:* The built-in player controller includes **0.12s coyote time**, **0.12s jump buffering**, and generalized water buoyancy across any scene with `waterLevel > -50`.

## Input & Camera

| Function | Description |
| :--- | :--- |
| `engine.isKeyDown(key)` / `wasKeyPressed(key)` | Query keyboard state (e.g. `"W"`, `"Space"`, `"R"`, `"H"`, `"J"`). |
| `engine.isMouseDown(btn)` / `wasMousePressed(btn)` | Query mouse buttons (`0` = LMB, `1` = RMB). |
| `engine.getCameraPos()` / `getCameraForward()` / `getCameraYawPitch()` | Query active camera transform. |
| `engine.setCameraOverride(enabled, x, y, z, yaw, pitch, fovDeg, rollRad)` | Drive a custom scripted camera (vehicles, cutscenes, parkour tilt). |
| `engine.setPlayerControlEnabled(enabled)` | Enable/disable default WASD character controller. |
| `engine.suppressDefaultLmb(suppress)` | Suppress default LMB sphere launcher during Play mode. |
| `engine.cameraShake(intensity, duration)` | Trigger decaying camera shake. |

## Environment, Audio, Animation, HUD & Timers

| Function | Description |
| :--- | :--- |
| `engine.getTime()` / `getDeltaTime()` | Engine elapsed time and frame delta. |
| `engine.getTimeOfDay()` / `setTimeOfDay(hours)` | Read/write sun time (`0..24`). |
| `engine.getLightIntensity(id)` / `setLightIntensity(id, val)` / `setLightColor(id, r, g, b)` | Animate dynamic lights. |
| `engine.playSound(clip, volume, pitch)` | Play a procedural sound (`impact_stone`, `impact_wood`, `whoosh`, `footstep`, etc.). |
| `engine.playAnimation(id, clipName, blendSec)` | Blend skeletal animation clips. |
| `engine.drawHudRect(x, y, w, h, r, g, b, a)` | Normalized `0..1` screen-space rectangle overlay. |
| `engine.drawHudText(x, y, text, r, g, b, a)` | Normalized `0..1` screen-space text overlay. |
| `engine.after(seconds, fn)` | Schedule a one-shot callback. |
| `engine.readGameFile(name)` / `writeGameFile(name, content)` | Sandboxed per-game save files under `<exeDir>/saves/`. |
| `engine.log(msg)` | Log to Console Log. |

## Multiplayer (Non-Blocking UDP)

| Function | Description |
| :--- | :--- |
| `engine.netHost(port)` | Bind UDP host socket (supports up to 16 peers, auto timeout pruning after 10s). |
| `engine.netJoin(host, port)` | Target a LAN host IP or `tools/helios_relay.py` relay server. |
| `engine.netClose()` | Close socket and clear peers/stats. |
| `engine.netSend(msg)` / `netBroadcast(msg)` | Broadcast UTF-8 payload (`<= 1400` B) to all peers (host) or server (client). |
| `engine.netSendTo(peerId, msg)` | Send payload directly to one peer ID (host mode). |
| `engine.netPoll()` | Returns array of `{ data = string, from = "ip:port", peerId = int }`. |
| `engine.netGetStats()` | Returns `{ hosting, connected, peerCount, pingMs, txPackets, rxPackets }`. |
| `engine.netGetPeers()` | Returns array of `{ id, addr, ageSec }`. |
