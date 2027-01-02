-- Helios Engine Multiplayer Client Synchronization (Luau)
-- Connects to tools/helios_server.py over non-blocking UDP, moves the local
-- client along a deterministic orbit path, sends POS: snapshots at 20 Hz,
-- smoothly interpolates the remote avatar (RemotePlayer), tracks replication
-- error and packet counts, and draws a minimal telemetry HUD.
--
-- Configuration precedence (no hardcoded machine paths):
--   1. Built-in defaults (127.0.0.1:7777, 20 Hz, circular orbit)
--   2. Optional file in <exeDir>/saves/ via engine.readGameFile:
--      "mp_client_config.json" or "mp_client_config.txt" (flat JSON or key=value)
--   3. Optional key=value pairs appended to the owning entity's name using '|', e.g.:
--      MpClient|id=client1|role=ALPHA|host=127.0.0.1|port=7777|phase=0|radius=4.8|autoCam=1
--
-- Note on Helios Luau API bindings:
--   - engine.netPollEx is NOT registered directly in src/systems/scripting.cpp;
--     engine.netPoll internally invokes bridge->netPollEx() and returns
--     { data = string, from = "ip:port", peerId = int } records. We check
--     `engine.netPollEx or engine.netPoll` for forward compatibility.
--   - engine.findEntity returns 0 (kInvalidEntity), not nil, when missing.

local STATE = {
    started = false,
    connected = false,
    cfg = nil,
    selfId = 0,
    localEntityId = 0,
    playerEntityId = 0,
    remoteEntityId = 0,
    sendAccum = 0.0,
    reportAccum = 0.0,
    orbitAngle = 0.0,
    seq = 0,
    txPosPackets = 0,
    rxPosPackets = 0,
    lastRemoteId = "",
    lastRemoteSeq = -1,
    hasRemote = false,
    lastRemoteRxTime = -999.0,
    localPos = {0.0, 1.0, 0.0},
    localYaw = 0.0,
    startPos = nil,
    remoteTarget = {0.0, -50.0, 0.0},
    remoteTargetYaw = 0.0,
    remoteCur = {0.0, -50.0, 0.0},
    remoteCurYaw = 0.0,
    replicationError = 0.0,
    maxReplicationError = 0.0,
    avgReplicationError = 0.0,
    errorSamples = 0,
}

local function isValidEntity(id)
    return id ~= nil and id > 0
end

local function trim(s)
    return (string.gsub(s, "^%s*(.-)%s*$", "%1"))
end

local function toBool(v, fallback)
    if v == nil then return fallback end
    local s = string.lower(tostring(v))
    if s == "1" or s == "true" or s == "yes" or s == "on" then return true end
    if s == "0" or s == "false" or s == "no" or s == "off" then return false end
    return fallback
end

local function parseRgb(str, fallback)
    if not str then return fallback end
    local r, g, b = string.match(str, "^([%-%d%.]+),([%-%d%.]+),([%-%d%.]+)$")
    if r and g and b then
        return { tonumber(r) or fallback[1], tonumber(g) or fallback[2], tonumber(b) or fallback[3] }
    end
    return fallback
end

local function applyKv(cfg, key, val)
    key = trim(key)
    val = trim(val)
    if key == "host" and #val > 0 then
        cfg.host = val
    elseif key == "port" then
        cfg.port = math.floor(tonumber(val) or cfg.port)
    elseif key == "id" or key == "clientId" then
        if #val > 0 then cfg.clientId = val end
    elseif key == "role" and #val > 0 then
        cfg.role = val
    elseif key == "sendHz" then
        cfg.sendHz = math.max(1.0, tonumber(val) or cfg.sendHz)
    elseif key == "radius" or key == "orbitRadius" then
        cfg.orbitRadius = math.max(0.0, tonumber(val) or cfg.orbitRadius)
    elseif key == "speed" or key == "orbitSpeed" then
        cfg.orbitSpeed = tonumber(val) or cfg.orbitSpeed
    elseif key == "phase" or key == "orbitPhase" then
        cfg.orbitPhase = tonumber(val) or cfg.orbitPhase
    elseif key == "cx" or key == "centerX" then
        cfg.centerX = tonumber(val) or cfg.centerX
    elseif key == "cy" or key == "centerY" then
        cfg.centerY = tonumber(val) or cfg.centerY
    elseif key == "cz" or key == "centerZ" then
        cfg.centerZ = tonumber(val) or cfg.centerZ
    elseif key == "interpRate" then
        cfg.interpRate = math.max(1.0, tonumber(val) or cfg.interpRate)
    elseif key == "localEntity" and #val > 0 then
        cfg.localEntity = val
    elseif key == "remoteEntity" and #val > 0 then
        cfg.remoteEntity = val
    elseif key == "drivePlayer" then
        cfg.drivePlayer = toBool(val, cfg.drivePlayer)
    elseif key == "autoCam" then
        cfg.autoCam = toBool(val, cfg.autoCam)
    elseif key == "report" then
        cfg.reportFile = val
    elseif key == "localTint" then
        cfg.localTint = parseRgb(val, cfg.localTint)
    elseif key == "remoteTint" then
        cfg.remoteTint = parseRgb(val, cfg.remoteTint)
    end
end

local function parseConfigText(cfg, raw)
    if not raw or #raw == 0 then return end
    local stripped = trim(raw)
    if string.sub(stripped, 1, 1) == "{" then
        -- Lightweight flat JSON object parser (no JSON stdlib in sandboxed Luau)
        for k, v in string.gmatch(stripped, '"([%w_]+)"%s*:%s*"([^"]*)"') do
            applyKv(cfg, k, v)
        end
        for k, v in string.gmatch(stripped, '"([%w_]+)"%s*:%s*([%-%d%.]+)') do
            applyKv(cfg, k, v)
        end
        for k, v in string.gmatch(stripped, '"([%w_]+)"%s*:%s*(true)') do
            applyKv(cfg, k, v)
        end
        for k, v in string.gmatch(stripped, '"([%w_]+)"%s*:%s*(false)') do
            applyKv(cfg, k, v)
        end
    else
        for line in string.gmatch(stripped, "[^\r\n]+") do
            local clean = trim(line)
            if #clean > 0 and string.sub(clean, 1, 1) ~= "#" then
                local k, v = string.match(clean, "^([%w_]+)%s*=%s*(.+)$")
                if k and v then applyKv(cfg, k, v) end
            end
        end
    end
end

local function loadConfig(selfId)
    local cfg = {
        host = "127.0.0.1",
        port = 7777,
        clientId = "client_" .. tostring(selfId),
        role = "CLIENT",
        sendHz = 20.0,
        orbitRadius = 4.5,
        orbitSpeed = 0.85,
        orbitPhase = 0.0,
        centerX = 0.0,
        centerY = 0.8,
        centerZ = 0.0,
        interpRate = 14.0,
        localEntity = "LocalAvatar",
        remoteEntity = "RemotePlayer",
        drivePlayer = true,
        autoCam = false,
        reportFile = "",
        localTint = {1.0, 0.72, 0.22},
        remoteTint = {0.22, 0.88, 1.0},
    }

    local rawJson = engine.readGameFile("mp_client_config.json")
    if rawJson then
        parseConfigText(cfg, rawJson)
    else
        local rawTxt = engine.readGameFile("mp_client_config.txt")
        if rawTxt then parseConfigText(cfg, rawTxt) end
    end

    local entityName = engine.getEntityName(selfId) or ""
    if string.find(entityName, "|", 1, true) then
        local first = true
        for seg in string.gmatch(entityName, "([^|]+)") do
            if first then
                first = false
            else
                local k, v = string.match(seg, "^([%w_]+)=(.*)$")
                if k and v then applyKv(cfg, k, v) end
            end
        end
    end

    return cfg
end

local function parsePosPacket(data)
    if not data or #data == 0 then return nil end

    -- Canonical CSV: POS:<clientId>:<seq>:<x>:<y>:<z>:<yaw>
    if string.sub(data, 1, 4) == "POS:" then
        local cid, seq, x, y, z, yaw = string.match(
            data,
            "^POS:([^:]+):([%-%d]+):([%-%d%.]+):([%-%d%.]+):([%-%d%.]+):([%-%d%.]+)"
        )
        if cid and x and y and z then
            return cid, tonumber(seq) or 0, tonumber(x) or 0.0, tonumber(y) or 0.0, tonumber(z) or 0.0, tonumber(yaw) or 0.0
        end
        return nil
    end

    -- JSON fallback: {"type":"pos","id":...,"seq":...,"x":...,"y":...,"z":...,"yaw":...}
    if string.sub(data, 1, 1) == "{" and string.find(data, '"pos"', 1, true) then
        local cid = string.match(data, '"id"%s*:%s*"([^"]+)"') or string.match(data, '"id"%s*:%s*([%w_%-]+)')
        local seq = tonumber(string.match(data, '"seq"%s*:%s*([%-%d]+)') or "0") or 0
        local x = tonumber(string.match(data, '"x"%s*:%s*([%-%d%.]+)'))
        local y = tonumber(string.match(data, '"y"%s*:%s*([%-%d%.]+)'))
        local z = tonumber(string.match(data, '"z"%s*:%s*([%-%d%.]+)'))
        local yaw = tonumber(string.match(data, '"yaw"%s*:%s*([%-%d%.]+)') or "0") or 0.0
        if cid and x and y and z then
            return cid, seq, x, y, z, yaw
        end
    end

    return nil
end

local function wrapAngleDiff(target, current)
    local diff = target - current
    local twoPi = math.pi * 2.0
    while diff > math.pi do diff = diff - twoPi end
    while diff < -math.pi do diff = diff + twoPi end
    return diff
end

local function escapeJsonStr(s)
    local out = string.gsub(tostring(s or ""), "\\", "\\\\")
    out = string.gsub(out, '"', '\\"')
    return out
end

local function writeReportIfConfigured(stats)
    local cfg = STATE.cfg
    if not cfg or not cfg.reportFile or #cfg.reportFile == 0 then return end
    local sp = STATE.startPos or STATE.localPos
    local lp = STATE.localPos
    local movedDist = math.sqrt((lp[1] - sp[1]) ^ 2 + (lp[2] - sp[2]) ^ 2 + (lp[3] - sp[3]) ^ 2)
    local json = string.format(
        '{"clientId":"%s","role":"%s","server":"%s:%d","connected":%s,"peerActive":%s,' ..
        '"lastRemoteId":"%s","lastRemoteSeq":%d,"txPosPackets":%d,"rxPosPackets":%d,' ..
        '"netTxPackets":%d,"netRxPackets":%d,"pingMs":%.3f,' ..
        '"replicationErrorM":%.4f,"avgReplicationErrorM":%.4f,"maxReplicationErrorM":%.4f,' ..
        '"localMovedDistM":%.4f,"localPos":[%.4f,%.4f,%.4f],"remotePos":[%.4f,%.4f,%.4f]}',
        escapeJsonStr(cfg.clientId),
        escapeJsonStr(cfg.role),
        escapeJsonStr(cfg.host),
        cfg.port,
        STATE.connected and "true" or "false",
        STATE.hasRemote and "true" or "false",
        escapeJsonStr(STATE.lastRemoteId),
        STATE.lastRemoteSeq,
        STATE.txPosPackets,
        STATE.rxPosPackets,
        math.floor(stats.txPackets or 0),
        math.floor(stats.rxPackets or 0),
        stats.pingMs or 0.0,
        STATE.replicationError,
        STATE.avgReplicationError,
        STATE.maxReplicationError,
        movedDist,
        lp[1], lp[2], lp[3],
        STATE.remoteCur[1], STATE.remoteCur[2], STATE.remoteCur[3]
    )
    engine.writeGameFile(cfg.reportFile, json)
end

local function sendPosSnapshot()
    local cfg = STATE.cfg
    STATE.seq = STATE.seq + 1
    local msg = string.format(
        "POS:%s:%d:%.4f:%.4f:%.4f:%.4f",
        cfg.clientId,
        STATE.seq,
        STATE.localPos[1],
        STATE.localPos[2],
        STATE.localPos[3],
        STATE.localYaw
    )
    if engine.netSend(msg) then
        STATE.txPosPackets = STATE.txPosPackets + 1
    end
end

local function updateOrbitTransform(dt)
    local cfg = STATE.cfg
    STATE.orbitAngle = STATE.orbitAngle + cfg.orbitSpeed * dt
    local x = cfg.centerX + math.cos(STATE.orbitAngle) * cfg.orbitRadius
    local z = cfg.centerZ + math.sin(STATE.orbitAngle) * cfg.orbitRadius
    local y = cfg.centerY
    local dx = -math.sin(STATE.orbitAngle)
    local dz = math.cos(STATE.orbitAngle)
    local yaw = math.atan2(-dx, -dz)

    STATE.localPos = {x, y, z}
    STATE.localYaw = yaw
    if not STATE.startPos then
        STATE.startPos = {x, y, z}
    end

    if isValidEntity(STATE.localEntityId) then
        engine.setEntityPos(STATE.localEntityId, x, y, z)
        engine.setEntityRot(STATE.localEntityId, 0.0, yaw, 0.0)
    end
    if cfg.drivePlayer and isValidEntity(STATE.playerEntityId) then
        engine.setEntityPos(STATE.playerEntityId, x, y, z)
        engine.setEntityRot(STATE.playerEntityId, 0.0, yaw, 0.0)
    end
end

function onStart(selfId)
    if STATE.started then return end
    STATE.started = true
    STATE.selfId = selfId
    STATE.cfg = loadConfig(selfId)
    STATE.orbitAngle = STATE.cfg.orbitPhase

    STATE.playerEntityId = engine.findEntity("Player")
    if STATE.cfg.drivePlayer and isValidEntity(STATE.playerEntityId) then
        engine.setPlayerControlEnabled(false)
    end

    STATE.localEntityId = engine.findEntity(STATE.cfg.localEntity)
    if not isValidEntity(STATE.localEntityId) then
        STATE.localEntityId = engine.spawnEntity("LocalAvatar", "Cube", "CarvedMarble", STATE.cfg.centerX, STATE.cfg.centerY, STATE.cfg.centerZ)
        if isValidEntity(STATE.localEntityId) then
            engine.setEntityScale(STATE.localEntityId, 0.65, 1.6, 0.65)
            engine.setEntityTint(STATE.localEntityId, STATE.cfg.localTint[1], STATE.cfg.localTint[2], STATE.cfg.localTint[3], 1.0)
        end
    end

    STATE.remoteEntityId = engine.findEntity(STATE.cfg.remoteEntity)
    if not isValidEntity(STATE.remoteEntityId) then
        STATE.remoteEntityId = engine.spawnEntity(STATE.cfg.remoteEntity, "Cube", "CarPaintCyan", 0.0, -50.0, 0.0)
        if isValidEntity(STATE.remoteEntityId) then
            engine.setEntityScale(STATE.remoteEntityId, 0.65, 1.6, 0.65)
        end
    end
    if isValidEntity(STATE.remoteEntityId) then
        engine.setEntityTint(STATE.remoteEntityId, STATE.cfg.remoteTint[1], STATE.cfg.remoteTint[2], STATE.cfg.remoteTint[3], 1.0)
        engine.setEntityVisible(STATE.remoteEntityId, false)
    end

    if STATE.cfg.autoCam then
        engine.setCameraOverride(true, 0.0, 7.2, 13.5, 0.0, -0.42, 62.0, 0.0)
    end

    updateOrbitTransform(0.0)

    STATE.connected = engine.netJoin(STATE.cfg.host, STATE.cfg.port)
    if STATE.connected then
        sendPosSnapshot()
        engine.log(string.format("[mp_client_sync] %s joined %s:%d (id=%s)", STATE.cfg.role, STATE.cfg.host, STATE.cfg.port, STATE.cfg.clientId))
    else
        engine.log(string.format("[mp_client_sync] %s failed to join %s:%d", STATE.cfg.role, STATE.cfg.host, STATE.cfg.port))
    end
end

function onUpdate(selfId, dt)
    if not STATE.started then onStart(selfId) end

    local safeDt = math.max(0.0, math.min(dt or 0.016, 0.1))
    local now = engine.getTime()
    local cfg = STATE.cfg

    updateOrbitTransform(safeDt)

    -- 20 Hz (configurable) authoritative position upload
    if STATE.connected then
        local sendInterval = 1.0 / cfg.sendHz
        STATE.sendAccum = STATE.sendAccum + safeDt
        if STATE.sendAccum >= sendInterval then
            STATE.sendAccum = STATE.sendAccum - sendInterval
            if STATE.sendAccum > sendInterval then STATE.sendAccum = 0.0 end
            sendPosSnapshot()
        end
    end

    -- Drain incoming packets (netPoll delegates to bridge->netPollEx internally and drives __H_PING heartbeats)
    local pollNet = engine.netPollEx or engine.netPoll
    if STATE.connected and pollNet then
        local pkts = pollNet()
        if pkts then
            for _, pkt in ipairs(pkts) do
                local cid, seq, rx, ry, rz, ryaw = parsePosPacket(pkt.data)
                if cid and cid ~= cfg.clientId then
                    STATE.rxPosPackets = STATE.rxPosPackets + 1
                    STATE.lastRemoteId = cid
                    STATE.lastRemoteSeq = seq
                    STATE.lastRemoteRxTime = now
                    STATE.remoteTarget = {rx, ry, rz}
                    STATE.remoteTargetYaw = ryaw
                    if not STATE.hasRemote then
                        STATE.hasRemote = true
                        STATE.remoteCur = {rx, ry, rz}
                        STATE.remoteCurYaw = ryaw
                        if isValidEntity(STATE.remoteEntityId) then
                            engine.setEntityVisible(STATE.remoteEntityId, true)
                            engine.setEntityPos(STATE.remoteEntityId, rx, ry, rz)
                            engine.setEntityRot(STATE.remoteEntityId, 0.0, ryaw, 0.0)
                        end
                    end
                end
            end
        end
    end

    -- Smooth exponential interpolation for RemotePlayer + replication error tracking
    if STATE.hasRemote then
        local alpha = 1.0 - math.exp(-cfg.interpRate * safeDt)
        local cx = STATE.remoteCur[1] + (STATE.remoteTarget[1] - STATE.remoteCur[1]) * alpha
        local cy = STATE.remoteCur[2] + (STATE.remoteTarget[2] - STATE.remoteCur[2]) * alpha
        local cz = STATE.remoteCur[3] + (STATE.remoteTarget[3] - STATE.remoteCur[3]) * alpha
        local cyaw = STATE.remoteCurYaw + wrapAngleDiff(STATE.remoteTargetYaw, STATE.remoteCurYaw) * alpha
        STATE.remoteCur = {cx, cy, cz}
        STATE.remoteCurYaw = cyaw

        if isValidEntity(STATE.remoteEntityId) then
            engine.setEntityPos(STATE.remoteEntityId, cx, cy, cz)
            engine.setEntityRot(STATE.remoteEntityId, 0.0, cyaw, 0.0)
        end

        local ex = STATE.remoteTarget[1] - cx
        local ey = STATE.remoteTarget[2] - cy
        local ez = STATE.remoteTarget[3] - cz
        local err = math.sqrt(ex * ex + ey * ey + ez * ez)
        STATE.replicationError = err
        if err > STATE.maxReplicationError then STATE.maxReplicationError = err end
        STATE.errorSamples = STATE.errorSamples + 1
        STATE.avgReplicationError = STATE.avgReplicationError + (err - STATE.avgReplicationError) / STATE.errorSamples
    end

    local peerFresh = STATE.hasRemote and (now - STATE.lastRemoteRxTime) < 3.0
    local stats = engine.netGetStats() or {}

    -- Periodic telemetry report (only when report=... is configured)
    if #cfg.reportFile > 0 then
        STATE.reportAccum = STATE.reportAccum + safeDt
        if STATE.reportAccum >= 0.15 then
            STATE.reportAccum = 0.0
            writeReportIfConfigured(stats)
        end
    end

    -- Minimal status HUD
    local accentR, accentG, accentB = 0.94, 0.34, 0.32
    local statusText = "OFFLINE"
    if STATE.connected then
        if peerFresh then
            accentR, accentG, accentB = 0.28, 0.90, 0.62
            statusText = "SYNCED"
        else
            accentR, accentG, accentB = 0.95, 0.72, 0.25
            statusText = "WAITING"
        end
    end

    engine.drawHudRect(0.018, 0.024, 0.305, 0.114, 0.05, 0.06, 0.09, 0.82)
    engine.drawHudRect(0.018, 0.024, 0.005, 0.114, accentR, accentG, accentB, 0.98)
    engine.drawHudText(
        0.030, 0.034,
        string.format("MP %s  |  %s  |  %s:%d", cfg.role, statusText, cfg.host, cfg.port),
        0.96, 0.94, 0.88, 1.0, 1.0
    )
    engine.drawHudText(
        0.030, 0.060,
        string.format("RTT %.1fms  |  TX %d  |  POS RX %d (raw %d)",
            stats.pingMs or 0.0,
            STATE.txPosPackets,
            STATE.rxPosPackets,
            math.floor(stats.rxPackets or 0)),
        0.74, 0.88, 0.92, 0.95, 0.86
    )
    local peerLine = peerFresh
        and string.format("PEER %s (#%d)  |  ERR %.3fm", STATE.lastRemoteId, STATE.lastRemoteSeq, STATE.replicationError)
        or "PEER: waiting for remote POS..."
    engine.drawHudText(0.030, 0.086, peerLine, accentR, accentG, accentB, 0.95, 0.86)
    engine.drawHudText(
        0.030, 0.111,
        string.format("LOCAL (%.1f, %.1f, %.1f)", STATE.localPos[1], STATE.localPos[2], STATE.localPos[3]),
        0.78, 0.80, 0.85, 0.90, 0.80
    )
end
