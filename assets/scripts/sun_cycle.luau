-- Helios Engine showcase script: optional slow atmospheric day/night cycle
-- Disabled by default in the Temple Courtyard scene so initial shots remain in golden morning sun.
-- Enable via Details Inspector -> Script -> Enabled to watch shadows sweep across the courtyard.

local hoursPerSecond = 0.12 -- Full 24h cycle in ~200 seconds

function onStart(entity)
    engine.log("[sun_cycle] Enabled smooth time-of-day cycle (" .. tostring(hoursPerSecond) .. " h/s)")
end

function onUpdate(entity, dt)
    local tod = engine.getTimeOfDay()
    tod = (tod + dt * hoursPerSecond) % 24.0
    engine.setTimeOfDay(tod)
end
