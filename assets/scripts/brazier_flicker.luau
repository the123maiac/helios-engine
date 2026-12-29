-- Helios Engine showcase script: organic multi-frequency warm firelight flicker
-- Attach to any brazier light entity (uses initial position as a unique phase seed).

local baseIntensity = nil
local basePos = nil
local phaseOffset = 0.0

function onStart(entity)
    local x, y, z = engine.getEntityPos(entity)
    basePos = { x = x, y = y, z = z }
    baseIntensity = engine.getLightIntensity(entity)
    if not baseIntensity or baseIntensity <= 0.0 then
        baseIntensity = 44.0
    end
    -- Deterministic spatial phase so adjacent braziers never flicker in lockstep
    phaseOffset = (x * 1.73 + z * 2.41 + y * 0.67) % 6.2831853
end

function onUpdate(entity, dt)
    if not baseIntensity then
        onStart(entity)
    end

    local t = engine.getTime() + phaseOffset

    -- Layered incommensurate sinusoids + pseudo-stochastic ember pop
    local waveA = math.sin(t * 7.3) * 0.50
    local waveB = math.sin(t * 17.9 + 1.4) * 0.30
    local waveC = math.sin(t * 31.1 + 3.7) * 0.20
    local slowSwell = math.sin(t * 1.85 + 0.5) * 0.08
    local gust = math.max(0.0, math.sin(t * 4.13) * math.sin(t * 11.7)) * 0.22

    local flicker = 1.0 + 0.14 * (waveA + waveB + waveC) + slowSwell + gust
    flicker = math.max(0.68, math.min(1.42, flicker))

    engine.setLightIntensity(entity, baseIntensity * flicker)

    -- Subtle warm-to-amber color temperature shift with flame height
    local heat = math.max(0.0, math.min(1.0, (flicker - 0.72) / 0.65))
    local r = 1.00
    local g = 0.44 + 0.24 * heat
    local b = 0.12 + 0.16 * heat
    engine.setLightColor(entity, r, g, b)

    -- Slight flame dance offset so shadows gently breathe on surrounding columns
    local swayX = math.sin(t * 5.7) * 0.025 + math.sin(t * 13.3) * 0.012
    local swayY = math.sin(t * 8.1) * 0.035
    local swayZ = math.cos(t * 6.3) * 0.025 + math.sin(t * 15.1) * 0.010
    engine.setEntityPos(entity, basePos.x + swayX, basePos.y + swayY, basePos.z + swayZ)
end
