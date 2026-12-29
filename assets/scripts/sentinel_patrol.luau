-- Helios Engine 3.0 showcase script: Sentinel Guardian skeletal patrol & animation state machine
-- Uses: engine.playAnimation, engine.setEntityPos/Rot, engine.after, engine.playSound, onCollision

local center = nil
local radius = 2.0
local angle = 0.0
local state = "walk"
local stateTimer = 0.0
local angularSpeed = 0.42
local bobPhase = 0.0

local function switchState(entity, nextState, duration, fade)
    state = nextState
    stateTimer = duration
    engine.playAnimation(entity, nextState, fade or 0.32, true)
end

function onStart(entity)
    local x, y, z = engine.getEntityPos(entity)
    center = { x = x, y = y, z = z }
    angle = 0.0
    switchState(entity, "Walk", 9.0, 0.25)
    engine.log("[sentinel_patrol] Guardian initialized at (" .. string.format("%.1f, %.1f, %.1f", x, y, z) .. ")")
end

function onUpdate(entity, dt)
    if not center then
        onStart(entity)
    end

    stateTimer = stateTimer - dt
    bobPhase = bobPhase + dt

    if state == "Walk" then
        angle = angle + angularSpeed * dt
        local px = center.x + math.cos(angle) * radius
        local pz = center.z + math.sin(angle) * radius
        -- Face tangent direction of circular patrol path (right-handed Y-up, -Z forward)
        local dx = -math.sin(angle)
        local dz = math.cos(angle)
        local yaw = math.atan2(-dx, -dz)
        engine.setEntityPos(entity, px, center.y, pz)
        engine.setEntityRot(entity, 0.0, yaw, 0.0)

        if stateTimer <= 0.0 then
            switchState(entity, "Wave", 3.6, 0.35)
        end
    elseif state == "Wave" then
        if stateTimer <= 0.0 then
            switchState(entity, "Idle", 2.4, 0.35)
        end
    else
        if stateTimer <= 0.0 then
            switchState(entity, "Walk", 9.0, 0.35)
        end
    end
end

function onCollision(entity, otherId, speed, x, y, z)
    if speed and speed > 2.2 then
        engine.playSound("impact_stone", math.min(1.0, speed / 12.0), x, y, z)
        if state ~= "Wave" then
            switchState(entity, "Wave", 2.8, 0.2)
            engine.after(3.0, function()
                if state == "Wave" then
                    switchState(entity, "Walk", 8.0, 0.3)
                end
            end)
        end
    end
end
