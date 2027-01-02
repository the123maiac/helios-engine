-- Solar Arena: Complete playable example game for Helios Engine
-- Features: rotating solar orbs, overlapSphere pickups, jump pad, coyote/buffer HUD,
-- dynamic crate tower reset [R], and multi-peer UDP multiplayer ([H] Host / [J] Join).

local GAME = {
    started = false,
    score = 0,
    totalOrbs = 5,
    elapsed = 0.0,
    won = false,
    jumpCooldown = 0.0,
    netRole = "OFFLINE",
    netTimer = 0.0,
    orbIds = {},
    orbBaseY = {},
    orbCollected = {},
    remoteAvatarId = nil,
    remoteTarget = {0, -50, 0},
    jumpPadId = nil,
    playerId = nil,
}

local function resetOrbs()
    GAME.score = 0
    GAME.elapsed = 0.0
    GAME.won = false
    for i = 1, GAME.totalOrbs do
        local id = GAME.orbIds[i]
        if id then
            engine.setEntityVisible(id, true)
            GAME.orbCollected[i] = false
        end
    end
end

local function splitCsv(s)
    local out = {}
    for part in string.gmatch(s, "([^,]+)") do
        out[#out + 1] = part
    end
    return out
end

function onStart(selfId)
    if GAME.started then return end
    GAME.started = true
    GAME.playerId = engine.findEntity("Player")
    GAME.jumpPadId = engine.findEntity("JumpPad")

    for i = 1, GAME.totalOrbs do
        local id = engine.findEntity("SolarOrb_" .. tostring(i))
        GAME.orbIds[i] = id
        GAME.orbCollected[i] = false
        if id then
            local _, y, _ = engine.getEntityPos(id)
            GAME.orbBaseY[i] = y
        end
    end

    GAME.remoteAvatarId = engine.findEntity("RemotePlayer")
    if GAME.remoteAvatarId then
        engine.setEntityVisible(GAME.remoteAvatarId, false)
    end
    engine.log("[SolarArena] Ready! Collect 5 Solar Orbs. [R] Reset | [H] Host | [J] Join 127.0.0.1:7777")
end

function onUpdate(selfId, dt)
    if not GAME.started then onStart(selfId) end

    local t = engine.getTime()
    if not GAME.won then
        GAME.elapsed = GAME.elapsed + dt
    end
    GAME.jumpCooldown = math.max(0.0, GAME.jumpCooldown - dt)

    -- Reset run
    if engine.wasKeyPressed("R") then
        resetOrbs()
        if GAME.playerId then
            engine.setEntityPos(GAME.playerId, 0.0, 1.2, 10.0)
        end
        engine.playSound("whoosh", 0.5, 1.15)
    end

    -- Host / Join UDP multiplayer
    if engine.wasKeyPressed("H") then
        if engine.netHost(7777) then
            GAME.netRole = "HOST :7777"
            engine.log("[SolarArena] Hosting UDP on port 7777")
        else
            GAME.netRole = "HOST ERR"
        end
    end
    if engine.wasKeyPressed("J") then
        if engine.netJoin("127.0.0.1", 7777) then
            GAME.netRole = "CLIENT"
            engine.netSend("POS,0,1.2,10")
            engine.log("[SolarArena] Joined 127.0.0.1:7777")
        else
            GAME.netRole = "JOIN ERR"
        end
    end

    -- Animate & check Solar Orb pickups via overlapSphere
    local px, py, pz = 0, 0, 0
    if GAME.playerId then
        px, py, pz = engine.getEntityPos(GAME.playerId)
    end

    for i = 1, GAME.totalOrbs do
        local id = GAME.orbIds[i]
        if id and not GAME.orbCollected[i] then
            local ox, _, oz = engine.getEntityPos(id)
            local bobY = (GAME.orbBaseY[i] or 1.6) + math.sin(t * 2.6 + i * 1.1) * 0.25
            engine.setEntityPos(id, ox, bobY, oz)
            local rx, ry, rz = engine.getEntityRot(id)
            engine.setEntityRot(id, rx, ry + dt * 2.0, rz)

            local nearby = engine.overlapSphere(ox, bobY, oz, 1.75)
            for _, nid in ipairs(nearby) do
                if GAME.playerId and nid == GAME.playerId then
                    GAME.orbCollected[i] = true
                    engine.setEntityVisible(id, false)
                    GAME.score = GAME.score + 1
                    engine.playSound("impact_stone", 0.55, 1.25 + GAME.score * 0.08)
                    engine.cameraShake(0.35, 0.14)
                    if GAME.score >= GAME.totalOrbs then
                        GAME.won = true
                        engine.playSound("relic_hum", 0.75, 1.1)
                        engine.log(string.format("[SolarArena] VICTORY in %.2fs!", GAME.elapsed))
                    end
                    break
                end
            end
        end
    end

    -- Jump pad boost
    if GAME.jumpPadId and GAME.playerId and GAME.jumpCooldown <= 0.0 then
        local jx, jy, jz = engine.getEntityPos(GAME.jumpPadId)
        local dx = px - jx
        local dz = pz - jz
        local dy = py - jy
        if (dx * dx + dz * dz) < 2.6 and math.abs(dy) < 1.3 then
            engine.setEntityPos(GAME.playerId, px, py + 5.2, pz)
            engine.cameraShake(0.45, 0.18)
            engine.playSound("whoosh", 0.7, 1.35)
            GAME.jumpCooldown = 0.85
        end
    end

    -- Multiplayer position sync (20 Hz)
    if GAME.netRole ~= "OFFLINE" then
        GAME.netTimer = GAME.netTimer + dt
        if GAME.netTimer >= 0.05 and GAME.playerId then
            GAME.netTimer = 0.0
            engine.netBroadcast(string.format("POS,%.2f,%.2f,%.2f", px, py, pz))
        end
        local pkts = engine.netPoll()
        for _, pkt in ipairs(pkts) do
            if pkt.data and string.sub(pkt.data, 1, 4) == "POS," then
                local parts = splitCsv(pkt.data)
                if #parts >= 4 and GAME.remoteAvatarId then
                    local rx = tonumber(parts[2]) or 0
                    local ry = tonumber(parts[3]) or 1
                    local rz = tonumber(parts[4]) or 0
                    GAME.remoteTarget = {rx, ry + 0.9, rz}
                    engine.setEntityVisible(GAME.remoteAvatarId, true)
                end
            end
        end
        if GAME.remoteAvatarId and GAME.remoteTarget[2] > -20 then
            local cx, cy, cz = engine.getEntityPos(GAME.remoteAvatarId)
            local alpha = math.min(1.0, dt * 14.0)
            engine.setEntityPos(
                GAME.remoteAvatarId,
                cx + (GAME.remoteTarget[1] - cx) * alpha,
                cy + (GAME.remoteTarget[2] - cy) * alpha,
                cz + (GAME.remoteTarget[3] - cz) * alpha
            )
        end
    end

    -- Minimal HUD (positioned clear of the editor's top-left viewport badge)
    local stats = engine.netGetStats()
    engine.drawHudRect(0.015, 0.080, 0.255, 0.115, 0.06, 0.07, 0.09, 0.76)
    engine.drawHudText(0.025, 0.092, string.format("SOLAR ARENA  |  ORBS %d / %d", GAME.score, GAME.totalOrbs), 0.96, 0.78, 0.34, 1.0)
    engine.drawHudText(0.025, 0.122, string.format("TIME %.1fs  |  GROUNDED: %s", GAME.elapsed, engine.isPlayerGrounded() and "YES" or "AIR"), 0.88, 0.90, 0.94, 0.95)
    local netLine = string.format("NET: %s (%d peers, %.0fms)", GAME.netRole, stats.peerCount or 0, stats.pingMs or 0)
    engine.drawHudText(0.025, 0.152, netLine, 0.42, 0.84, 0.76, 0.95)

    if GAME.won then
        engine.drawHudRect(0.32, 0.14, 0.36, 0.08, 0.08, 0.16, 0.10, 0.88)
        engine.drawHudText(0.36, 0.165, string.format("ARENA CLEARED in %.2fs! Press [R] to play again", GAME.elapsed), 0.45, 0.98, 0.62, 1.0)
    end
end
