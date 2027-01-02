# Helios Engine — Multiplayer Guide (LAN & Relay)

Helios includes a built-in **non-blocking UDP networking stack** exposed to Luau (`engine.net*`), plus a zero-dependency **Python UDP room relay server** ([`tools/helios_relay.py`](../tools/helios_relay.py)) for playing across the internet without port forwarding.

## Features
- Up to **16 simultaneous peers** per host with monotonic `peerId`s
- Automatic **RTT ping measurement** (`__H_PING` / `__H_PONG` filtered transparently from gameplay packets)
- Automatic **disconnect pruning** for peers silent > `10s`
- Direct unicast (`engine.netSendTo`) and broadcast (`engine.netBroadcast`)
- Live stats via `engine.netGetStats()` and active roster via `engine.netGetPeers()`

## Option 1: Direct LAN / Localhost Testing

1. Open `assets/scenes/arena_starter.json` in two instances of Helios (or exported `helios_runtime.exe`).
2. Press **`F5`** in both windows.
3. Press **`H`** in Window 1 to **Host** on UDP port `7777`.
4. Press **`J`** in Window 2 to **Join** `127.0.0.1:7777` (or the host's LAN IP).
5. Both players see each other's synced avatar cube moving live, along with peer count and ping in the HUD!

## Option 2: Internet Play via `tools/helios_relay.py`

Run the relay server on any machine with a public UDP port (e.g. a small VPS or Railway/Fly container):

```bash
python tools/helios_relay.py --host 0.0.0.0 --port 7777
```

**Relay Protocol:**
- Send `JOIN:<ROOM>` (e.g. `JOIN:ARENA`) -> server responds `JOINED:ARENA:<peerId>`
- Send `LEAVE` to exit the room
- Any other datagram (`<= 1400` B) is relayed raw to every other active peer in the same room
- `__H_PING:<t>` is echoed directly as `__H_PONG:<t>` for live RTT ping

Example Luau snippet:

```lua
function joinRelay(host, port, room)
    if engine.netJoin(host, port) then
        engine.netSend("JOIN:" .. room)
    end
end
```
