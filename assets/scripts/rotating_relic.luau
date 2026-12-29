-- Helios Engine showcase script: levitating & interlocking sun-bronze astrolabe relic
-- Automatically adapts rotation axes depending on entity name (Core / Outer / Middle / Inner ring).

local basePos = nil
local mode = "core"

function onStart(entity)
    local x, y, z = engine.getEntityPos(entity)
    basePos = { x = x, y = y, z = z }

    local name = string.lower(engine.getEntityName(entity) or "")
    if string.find(name, "outer") then
        mode = "outer"
    elseif string.find(name, "middle") then
        mode = "middle"
    elseif string.find(name, "inner") then
        mode = "inner"
    elseif string.find(name, "light") then
        mode = "light"
    else
        mode = "core"
    end
end

function onUpdate(entity, dt)
    if not basePos then
        onStart(entity)
    end

    local t = engine.getTime()
    local bob = math.sin(t * 1.15) * 0.085
    engine.setEntityPos(entity, basePos.x, basePos.y + bob, basePos.z)

    if mode == "outer" then
        engine.setEntityRot(entity, math.sin(t * 0.25) * 0.12, t * 0.32, 0.22 + math.cos(t * 0.18) * 0.06)
    elseif mode == "middle" then
        engine.setEntityRot(entity, 0.48 + t * 0.44, -t * 0.27, math.sin(t * 0.35) * 0.18)
    elseif mode == "inner" then
        engine.setEntityRot(entity, -t * 0.62, t * 0.51, 0.78 + t * 0.39)
    elseif mode == "light" then
        local pulse = 1.0 + 0.12 * math.sin(t * 2.4)
        engine.setLightIntensity(entity, 14.0 * pulse)
    else
        -- Sun relic core: slow regal spin + gentle breathing pulse
        engine.setEntityRot(entity, math.sin(t * 0.65) * 0.16, t * 0.78, math.cos(t * 0.48) * 0.10)
    end
end
