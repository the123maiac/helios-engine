-- Helios Engine showcase script: gentle orbital drift for glowing sanctuary accent orbs

local anchorPos = nil
local orbitRadius = 0.42
local orbitSpeed = 0.65
local phase = 0.0

function onStart(entity)
    local x, y, z = engine.getEntityPos(entity)
    anchorPos = { x = x, y = y, z = z }
    phase = (x * 1.37 + z * 2.19) % 6.2831853

    local name = string.lower(engine.getEntityName(entity) or "")
    if string.find(name, "east") then
        orbitSpeed = -0.58
    elseif string.find(name, "west") then
        orbitSpeed = 0.62
    end
end

function onUpdate(entity, dt)
    if not anchorPos then
        onStart(entity)
    end

    local t = engine.getTime() * orbitSpeed + phase
    local ox = math.cos(t) * orbitRadius
    local oz = math.sin(t) * orbitRadius
    local oy = math.sin(t * 1.9 + phase) * 0.18

    engine.setEntityPos(entity, anchorPos.x + ox, anchorPos.y + oy, anchorPos.z + oz)
    engine.setEntityRot(entity, t * 0.9, t * 1.3, math.sin(t) * 0.4)
end
