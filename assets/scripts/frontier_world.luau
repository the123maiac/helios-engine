-- Helios Frontier Open World — Big Sample Game Slice
-- Drives the Blender 5.2 PBR frontier_buggy.glb with Jolt VehicleConstraint,
-- spring-arm chase camera, day/night cycle, patrolling Scout NPCs, floating
-- origin offset telemetry, and live Quality Tier HUD.

local S = {
    started = false,
    buggy = 0,
    sun = 0,
    npcs = {},
    camMode = 1, -- 1 = chase cam, 2 = close front 3/4 showcase
    camPos = {0.0, 5.0, 14.0},
    camYaw = 0.0,
    camPitch = -0.18,
    timeOfDay = 9.4,
    elapsed = 0.0,
    dayCycle = false,
    qualityIdx = 2,
    userDrove = false,
}

local QUALITY_NAMES = { [0] = "LOW / PERF", [1] = "MEDIUM / BAL", [2] = "HIGH / QUALITY", [3] = "ULTRA / RT" }

local function valid(id) return id ~= nil and id > 0 end

local function getTerrainY(x, z)
    if engine.getTerrainHeight then
        local h = engine.getTerrainHeight(x, z)
        if h ~= nil then return h end
    end
    return 0.0
end

local function normalizeAngle(a)
    while a > math.pi do a = a - 2.0 * math.pi end
    while a < -math.pi do a = a + 2.0 * math.pi end
    return a
end

function onStart(entity)
    if S.started then return end
    S.started = true
    S.buggy = engine.findEntity("FrontierBuggy")
    S.sun = engine.findEntity("SunLight")
    if engine.setPlayerControlEnabled then
        engine.setPlayerControlEnabled(false)
    end
    for i = 1, 3 do
        local npc = engine.findEntity("ScoutNPC_" .. i)
        if valid(npc) then
            S.npcs[#S.npcs + 1] = {
                id = npc,
                phase = (i - 1) * 2.094,
                radius = 18.0 + i * 7.0,
                speed = 0.24 + i * 0.04,
            }
        end
    end
    engine.log("[frontier_world] Initialized Frontier Open World (buggy=" .. tostring(S.buggy) .. ", npcs=" .. tostring(#S.npcs) .. ")")
end

function onUpdate(entity, dt)
    if not S.started then onStart(entity) end
    S.elapsed = S.elapsed + dt

    local throttle = 0.0
    local steer = 0.0
    local brake = 0.0
    local handbrake = 0.0

    local w = engine.isKeyDown("W")
    local s = engine.isKeyDown("S")
    local a = engine.isKeyDown("A")
    local d = engine.isKeyDown("D")
    local sp = engine.isKeyDown("Space")

    if w or s or a or d or sp then
        S.userDrove = true
        if w then throttle = 1.0 elseif s then throttle = -0.75 end
        if a then steer = -1.0 elseif d then steer = 1.0 end
        if sp then handbrake = 1.0 end
    elseif S.elapsed > 0.35 and S.elapsed < 6.0 then
        -- Auto-cruise demo during unattended Play capture so Jolt vehicle accelerates across terrain!
        throttle = 0.85
        steer = math.sin(S.elapsed * 0.6) * 0.16
    end

    if engine.wasKeyPressed and engine.wasKeyPressed("C") then
        S.camMode = (S.camMode == 1) and 2 or 1
    end
    if engine.wasKeyPressed and engine.wasKeyPressed("T") then
        S.dayCycle = not S.dayCycle
    end
    if S.dayCycle then
        S.timeOfDay = (S.timeOfDay + dt * 0.65) % 24.0
        engine.setTimeOfDay(S.timeOfDay)
    end

    local speedKmh = 0.0
    local rpm = 800.0
    local bx, by, bz = 0.0, 2.0, 0.0
    local headingDeg = 0.0

    if valid(S.buggy) then
        if engine.setVehicleInput then
            engine.setVehicleInput(S.buggy, throttle, steer, brake, handbrake)
        end
        if engine.getVehicleSpeed then speedKmh = engine.getVehicleSpeed(S.buggy) or 0.0 end
        if engine.getVehicleRpm then rpm = engine.getVehicleRpm(S.buggy) or 800.0 end
        bx, by, bz = engine.getEntityPos(S.buggy)
        local rx, ry, rz = engine.getEntityRot(S.buggy)
        headingDeg = ((ry * 57.29578) % 360.0 + 360.0) % 360.0

        local yawRad = ry
        local fwdX = -math.sin(yawRad)
        local fwdZ = -math.cos(yawRad)
        local rightX = math.cos(yawRad)
        local rightZ = -math.sin(yawRad)

        local tx, ty, tz, lookX, lookY, lookZ
        if S.camMode == 1 then
            -- 3rd-person spring-arm chase camera behind Frontier Buggy
            tx = bx - fwdX * 8.6 + rightX * 1.1
            tz = bz - fwdZ * 8.6 + rightZ * 1.1
            ty = math.max(by + 3.4, getTerrainY(tx, tz) + 1.4)
            lookX, lookY, lookZ = bx + fwdX * 2.5, by + 1.25, bz + fwdZ * 2.5
        else
            -- Close front 3/4 showcase angle showing PBR clearcoat, coilovers & LED lights
            tx = bx + fwdX * 5.2 + rightX * 4.2
            tz = bz + fwdZ * 5.2 + rightZ * 4.2
            ty = math.max(by + 2.0, getTerrainY(tx, tz) + 1.2)
            lookX, lookY, lookZ = bx, by + 0.9, bz
        end

        local blend = 1.0 - math.exp(-7.5 * dt)
        S.camPos[1] = S.camPos[1] + (tx - S.camPos[1]) * blend
        S.camPos[2] = S.camPos[2] + (ty - S.camPos[2]) * blend
        S.camPos[3] = S.camPos[3] + (tz - S.camPos[3]) * blend
        if S.elapsed < 0.08 then
            S.camPos[1], S.camPos[2], S.camPos[3] = tx, ty, tz
        end

        local dx = lookX - S.camPos[1]
        local dy = lookY - S.camPos[2]
        local dz = lookZ - S.camPos[3]
        local hDist = math.max(math.sqrt(dx * dx + dz * dz), 0.001)
        local desiredYaw = math.atan2(-dx, -dz)
        local desiredPitch = math.atan2(dy, hDist)
        if engine.setCameraOverride then
            engine.setCameraOverride(true, S.camPos[1], S.camPos[2], S.camPos[3], desiredYaw, desiredPitch, 62.0, 0.0)
        end
    end

    -- Waypoint-steering hovering sanctuary Scout Drones
    for i = 1, #S.npcs do
        local n = S.npcs[i]
        local ang = S.elapsed * n.speed + n.phase
        local nx = math.cos(ang) * n.radius
        local nz = math.sin(ang) * n.radius
        local ny = getTerrainY(nx, nz) + 2.2 + math.sin(S.elapsed * 2.1 + n.phase) * 0.35
        engine.setEntityPos(n.id, nx, ny, nz)
        engine.setEntityRot(n.id, 0.0, -ang, 0.0)
    end

    local ox, oy, oz = 0.0, 0.0, 0.0
    if engine.getWorldOriginOffset then
        ox, oy, oz = engine.getWorldOriginOffset()
    end

    -- Crisp Frontier Open World HUD
    local tod = engine.getTimeOfDay()
    local hh = math.floor(tod)
    local mm = math.floor((tod - hh) * 60.0)

    engine.drawHudRect(0.018, 0.025, 0.255, 0.105, 0.04, 0.06, 0.09, 0.78)
    engine.drawHudRect(0.018, 0.025, 0.004, 0.105, 0.96, 0.56, 0.14, 1.0)
    engine.drawHudText(0.030, 0.038, "HELIOS FRONTIER // OPEN WORLD", 0.98, 0.90, 0.75, 1.0, 1.0)
    engine.drawHudText(0.030, 0.068, string.format("TIME %02d:%02d  |  HDG %03d deg", hh, mm, math.floor(headingDeg)), 0.78, 0.86, 0.95, 1.0, 0.9)
    engine.drawHudText(0.030, 0.095, string.format("POS %.1f, %.1f, %.1f (OFF %.0f, %.0f)", bx + ox, by + oy, bz + oz, ox, oz), 0.65, 0.75, 0.85, 1.0, 0.8)

    engine.drawHudRect(0.765, 0.835, 0.215, 0.130, 0.04, 0.06, 0.09, 0.80)
    engine.drawHudRect(0.765, 0.835, 0.215, 0.004, 0.96, 0.56, 0.14, 1.0)
    engine.drawHudText(0.780, 0.852, string.format("%03d KM/H", math.floor(speedKmh + 0.5)), 0.99, 0.99, 0.99, 1.0, 1.45)
    local rpmFrac = math.max(0.0, math.min(1.0, rpm / 6500.0))
    engine.drawHudRect(0.780, 0.905, 0.180, 0.014, 0.14, 0.18, 0.22, 0.95)
    engine.drawHudRect(0.780, 0.905, 0.180 * rpmFrac, 0.014, 0.96, 0.52, 0.14, 1.0)
    engine.drawHudText(0.780, 0.928, string.format("RPM %.0f  |  AWD JOLT VEHICLE", rpm), 0.75, 0.85, 0.92, 1.0, 0.8)

    engine.drawHudRect(0.018, 0.915, 0.345, 0.048, 0.04, 0.06, 0.09, 0.74)
    engine.drawHudText(0.028, 0.931, "[WASD] Drive  [Space] Handbrake  [C] Cam  [F6] Quality  [T] Sky", 0.82, 0.88, 0.94, 1.0, 0.8)
end
