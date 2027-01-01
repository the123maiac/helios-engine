-- Helios Engine script debugger test fixture (keep line numbers stable)
local ticks = 0
local label = "probe"

local function bump(value)
    local nextValue = value + 1
    return nextValue
end

function onStart(entity)
    ticks = 0
    label = "started"
end

function onUpdate(entity, dt)
    local current = ticks
    ticks = bump(current)
end
