# Crowd Control TCP Bridge Protocol (v2)

Dolphin hosts a TCP server on `127.0.0.1` while a game is running, allowing the
Crowd Control application to read/write emulated memory, register emulator-side
memory freezes, and trigger emulator features without attaching to the Dolphin
process. This replaces the old `dolphin-crowdcontrol` integration that used
`ReadProcessMemory`/`WriteProcessMemory` plus `CreateRemoteThread` calls into
exported functions (`MemFreeze`, `uncache_jit`, `DisplayMessage`, ...).

- Implementation: `Source/Core/Core/CrowdControl.{h,cpp}`
- Port: `CrowdControlPort` in `[General]` of `Dolphin.ini`
  (`Config::MAIN_CROWD_CONTROL_PORT`). Default: `52224` (0xCC00).
  Set to `0` or a negative value to disable the server.
  Override at launch with `--crowd-control-port <port>` (also accepts
  `-C General.CrowdControlPort=<port>`).
- Lifecycle: the server starts when emulation starts and stops when emulation
  stops. The Crowd Control app should connect with retry/reconnect logic
  (connection refused simply means no game is running yet).
- Status indicator: while a game is running, a red, yellow, or green badge is drawn on
  the render window icon (title bar / taskbar): red = listening with no client,
  yellow = client connecting, green = client connected.
- One client is served at a time. A new connection replaces the existing one.
- When the client disconnects (or is replaced), all freezes are cleared and the
  controller modifiers (invert/swap) are reset, so a crashed client cannot
  leave effects running forever.

## Framing

All header fields are **little-endian** (both peers are x86/ARM64 hosts).
Memory *contents* are transferred as raw bytes, exactly as they appear in
guest memory - i.e. **big-endian** for typed GameCube/Wii values. The client
(ConnectorLib) remains responsible for byte-swapping typed values, same as it
was with `ReadProcessMemory`.

```text
Request:  u32 frame_size | u32 request_id | u8 opcode | body...
Response: u32 frame_size | u32 request_id | u8 result | body...
```

- `frame_size` counts everything after the `frame_size` field itself
  (so it is always `5 + len(body)`).
- `request_id` is chosen by the client and echoed verbatim in the response.
  Requests may be pipelined; responses are sent in request order, so the id is
  primarily a convenience/sanity check.
- A malformed frame (size < 5 or > ~128 MiB) causes the server to drop the
  connection.

## Result codes

| Value | Name                | Meaning                                          |
|-------|---------------------|--------------------------------------------------|
| 0x00  | Ok                  | Success                                          |
| 0x01  | InvalidAddress      | Address/size does not resolve to MEM1/MEM2       |
| 0x02  | InvalidRequest      | Malformed body for this opcode                   |
| 0x03  | EmulatorNotRunning  | Operation requires a running core                |
| 0x04  | UnknownOpcode       | Opcode not recognized                            |
| 0x05  | OperationFailed     | e.g. save-state stack empty on LoadStatePop      |

## Addressing

Addresses are guest effective addresses as used by the game and the packs:

- MEM1: `0x80000000`-`0x817FFFFF` (and the `0xC0000000` uncached mirror)
- MEM2 (Wii): `0x90000000`-`0x93FFFFFF` (and the `0xD0000000` mirror)

Reads and writes access guest RAM directly without pausing the CPU - the same
semantics as the old `ReadProcessMemory`/`WriteProcessMemory` approach. Writes
do **not** invalidate the JIT cache; after patching code, send
`InvalidateJitCache` (the equivalent of the old `uncache_jit`).

## Opcodes

### 0x00 - Ping
- Request body: empty
- Response body: `u32 protocol_version`

Use for liveness checks and version negotiation.

### 0x01 - ReadMemory
- Request body: `u32 address | u32 size`
- Response body: `size` raw bytes of guest memory

### 0x02 - WriteMemory
- Request body: `u32 address | raw bytes...` (length implied by frame size)
- Response body: empty

### 0x03 - FreezeMemory
- Request body: `u32 address | raw bytes...` (1-8 bytes, big-endian as in memory)
- Response body: empty

Registers (or replaces) a freeze at `address`. Dolphin re-writes the bytes once
per frame on the CPU thread, in the same pass that applies Gecko/AR codes -
identical timing to the old fork's `cc_patches`. To freeze a 32-bit value of
`999`, send `address` plus the 4 bytes `00 00 03 E7`.

### 0x04 - UnfreezeMemory
- Request body: `u32 address`
- Response body: empty

Removes the freeze at `address`. Succeeds even if no freeze exists.

### 0x05 - UnfreezeAll
- Request body: empty
- Response body: empty

### 0x06 - InvalidateJitCache
- Request body: empty (full cache clear, equivalent of `uncache_jit`),
  or `u32 address | u32 size` to invalidate only a range
- Response body: empty

### 0x07 - DisplayMessage
- Request body: `u32 duration_ms | UTF-8 text...`
- Response body: empty

Shows an on-screen-display message.

### 0x08 - GetGameInfo
- Request body: empty
- Response body:
  `u8 core_state | u32 mem1_size | u32 mem2_size | game_id (ASCII, rest of body)`

`core_state`: 0 = Uninitialized, 1 = Paused, 2 = Running, 3 = Stopping,
4 = Starting. `mem2_size` is 0 for GameCube games. `game_id` is the 6-character
game ID (e.g. `GALE01`); the connector should use this to verify the right game
is booted instead of scanning process memory.

### 0x09 - SaveStatePush
- Request body: empty
- Response body: empty

Saves a state to `CCAuto{N}.sav` and increments the stack counter
(old `SaveCCState`).

### 0x0A - LoadStatePop
- Request body: empty
- Response body: empty

Loads the top `CCAuto{N}.sav` and decrements the counter (old `LoadCCState`).
Returns `OperationFailed` if the stack is empty.

### 0x0B - SetInvertedControls
- Request body: `u8 controller_type | u8 controller_index | u32 inversion_flags`
- Response body: empty

Replaces the inversion flags for one emulated controller. The index is the zero-based
GameCube port or Wii Remote slot (0-3). Flags not supported by the selected controller
type cause `InvalidRequest`. A zero flags value clears inversions without changing swaps.

Controller types:

| Value | Type |
|-------|------|
| 0 | GameCube |
| 1 | Wii Remote |
| 2 | Nunchuk |
| 3 | Classic Controller |

Inversion flags:

| Bit | Name | Applies to |
|-----|------|------------|
| 0 | DPadHorizontal | GameCube, Wii Remote, Classic Controller |
| 1 | DPadVertical | GameCube, Wii Remote, Classic Controller |
| 2 | MainStickX | GameCube |
| 3 | MainStickY | GameCube |
| 4 | CStickX | GameCube |
| 5 | CStickY | GameCube |
| 6 | LeftStickX | Classic Controller |
| 7 | LeftStickY | Classic Controller |
| 8 | RightStickX | Classic Controller |
| 9 | RightStickY | Classic Controller |
| 10 | NunchukStickX | Nunchuk |
| 11 | NunchukStickY | Nunchuk |

### 0x0C - SetSwappedButtons
- Request body: `u8 controller_type | u8 controller_index | u32 swap_flags`
- Response body: empty

Replaces the button-swap flags for one emulated controller. The index and validation rules
match `SetInvertedControls`. A zero flags value clears swaps without changing inversions.

| Bit | Name | Applies to |
|-----|------|------------|
| 0 | AB | GameCube, Wii Remote, Classic Controller |
| 1 | XY | GameCube, Classic Controller |
| 2 | LR | GameCube, Classic Controller |
| 3 | OneTwo | Wii Remote |
| 4 | PlusMinus | Wii Remote, Classic Controller |
| 5 | CZ | Nunchuk |
| 6 | ZLZR | Classic Controller |

GameCube `AB` swaps both digital A/B and analog A/B values. `LR` swaps the digital trigger
buttons and analog trigger values. Classic Controller `LR` swaps its digital and analog
triggers.

The former ConnectorLib `InvertControls(bool)` and `SwapButtons(bool)` methods are
deprecated wrappers. They apply the corresponding legacy GameCube modifiers to all four
GameCube ports using the v2 requests.

### 0x0D - CompareSwap
- Request body: `u32 address | u8 test | u8 new_val`
- Response body: `u8 orig`

Reads the byte at `address`, returns it as `orig`, and writes `new_val` only if
`orig == test`. The read-compare-write happens in a single request so another
Crowd Control command cannot interleave between the read and the write. This
matches `INBitConnector.CompareSwap` semantics; callers compare `test` with
`orig` to see whether the write occurred.

## Mapping from ConnectorLib (`DolphinConnector`)

| Old mechanism                                   | New op                      |
|-------------------------------------------------|-----------------------------|
| `ReadProcessMemory` on located MEM1/MEM2        | `ReadMemory`                |
| `WriteProcessMemory`                            | `WriteMemory`               |
| `MemFreezeParams` remote call                   | `FreezeMemory`              |
| `MemUnfreezeParams` remote call                 | `UnfreezeMemory`            |
| `uncache_jit` remote call                       | `InvalidateJitCache`        |
| `DisplayMessageParams` remote call              | `DisplayMessage`            |
| `InvertControlsParams` / `SwapButtonsParams`    | `SetInvertedControls` / `SetSwappedButtons` |
| `CompareSwap` (read + conditional write)        | `CompareSwap`               |
| `SaveCCState` / `LoadCCState`                   | `SaveStatePush` / `LoadStatePop` |
| MEM1/MEM2 discovery via `VirtualQueryEx` scan   | `GetGameInfo` + fixed guest addressing |

Typed reads/writes (`Read8/16/32`, `WriteFloat`, `RangeAdd*`, `IsEqual*`, ...)
remain client-side helpers built on `ReadMemory`/`WriteMemory`, with the
connector performing big-endian conversion exactly as before.
