-- Helios Engine 3.0 showcase script: Minimal Play-Mode HUD & raycast readout via Luau
-- Uses: engine.drawHudRect, engine.drawHudText, engine.getTimeOfDay, engine.raycast

local function formatTime(hours)
    local h = math.floor(hours) % 24
    local m = math.floor((hours - math.floor(hours)) * 60.0) % 60
    return string.format("%02d:%02d", h, m)
end

function onStart(entity)
    engine.log("[hud_demo] Runtime HUD active.")
end

function onUpdate(entity, dt)
    -- Subtle top-left title & time badge (normalized screen coords 0..1)
    engine.drawHudRect(0.018, 0.025, 0.175, 0.056, 0.06, 0.07, 0.09, 0.62)
    engine.drawHudRect(0.018, 0.025, 0.004, 0.056, 0.90, 0.66, 0.23, 0.95)
    engine.drawHudText(0.030, 0.036, "HELIOS VALLEY  " .. formatTime(engine.getTimeOfDay()), 0.96, 0.93, 0.86, 0.95, 1.0)
    engine.drawHudText(0.030, 0.057, "WASD Move | Space Jump | LMB Launch", 0.72, 0.76, 0.82, 0.85, 0.82)

    -- Crisp center crosshair
    engine.drawHudRect(0.494, 0.499, 0.012, 0.002, 1.0, 0.95, 0.86, 0.80)
    engine.drawHudRect(0.499, 0.491, 0.002, 0.018, 1.0, 0.95, 0.86, 0.80)

    -- Compact bottom-left status strip
    engine.drawHudRect(0.018, 0.935, 0.215, 0.040, 0.06, 0.07, 0.09, 0.50)
    local t = engine.getTime()
    local pulse = 0.78 + 0.22 * math.sin(t * 2.2)
    engine.drawHudRect(0.026, 0.948, 0.008, 0.014, 0.92, 0.68, 0.22, pulse)
    engine.drawHudText(0.040, 0.946, "HW Ray Tracing + TSR Active", 0.88, 0.90, 0.94, 0.90, 0.86)
end
