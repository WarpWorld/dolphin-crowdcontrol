// Copyright 2026 Dolphin Emulator Project / Warp World
// SPDX-License-Identifier: GPL-2.0-or-later

// Crowd Control TCP bridge.
//
// Exposes a localhost TCP server while a game is running so that the Crowd Control
// application can read/write emulated memory, register emulator-side memory freezes,
// invalidate the JIT cache after code patches, display OSD messages, remap controls
// and push/pop save states - without attaching to the Dolphin process.
//
// The wire protocol is documented in docs/CrowdControlTCP.md.

#pragma once

#include <optional>

#include "Common/CommonTypes.h"

namespace Core
{
class CPUThreadGuard;
class System;
}  // namespace Core

struct GCPadStatus;

namespace WiimoteEmu
{
struct DesiredWiimoteState;
}  // namespace WiimoteEmu

namespace CrowdControl
{
// Bump on breaking wire protocol changes.
constexpr u32 PROTOCOL_VERSION = 2;

enum class ControllerType : u8
{
  GameCube = 0,
  WiiRemote = 1,
  Nunchuk = 2,
  Classic = 3,
  Count,
};

enum class InversionFlags : u32
{
  None = 0,
  DPadHorizontal = 1 << 0,
  DPadVertical = 1 << 1,
  MainStickX = 1 << 2,
  MainStickY = 1 << 3,
  CStickX = 1 << 4,
  CStickY = 1 << 5,
  LeftStickX = 1 << 6,
  LeftStickY = 1 << 7,
  RightStickX = 1 << 8,
  RightStickY = 1 << 9,
  NunchukStickX = 1 << 10,
  NunchukStickY = 1 << 11,
};

enum class SwapFlags : u32
{
  None = 0,
  AB = 1 << 0,
  XY = 1 << 1,
  LR = 1 << 2,
  OneTwo = 1 << 3,
  PlusMinus = 1 << 4,
  CZ = 1 << 5,
  ZLZR = 1 << 6,
};

constexpr InversionFlags operator|(InversionFlags lhs, InversionFlags rhs)
{
  return static_cast<InversionFlags>(static_cast<u32>(lhs) | static_cast<u32>(rhs));
}

constexpr InversionFlags operator&(InversionFlags lhs, InversionFlags rhs)
{
  return static_cast<InversionFlags>(static_cast<u32>(lhs) & static_cast<u32>(rhs));
}

constexpr SwapFlags operator|(SwapFlags lhs, SwapFlags rhs)
{
  return static_cast<SwapFlags>(static_cast<u32>(lhs) | static_cast<u32>(rhs));
}

constexpr SwapFlags operator&(SwapFlags lhs, SwapFlags rhs)
{
  return static_cast<SwapFlags>(static_cast<u32>(lhs) & static_cast<u32>(rhs));
}

struct ControllerModifiers
{
  InversionFlags inversions = InversionFlags::None;
  SwapFlags swaps = SwapFlags::None;
};

// Shown in the render window title while the TCP server is active.
enum class ConnectionStatus
{
  Inactive,      // Server not running (no game loaded).
  Disconnected,  // Listening, no client connected.
  Connecting,    // Client accepted, awaiting first message.
  Connected,     // Client connected and active.
};

// Starts/stops the TCP server. Called from the CPU thread during core startup/shutdown.
void Init(Core::System& system, u16 port);
void Shutdown();
bool IsActive();
ConnectionStatus GetConnectionStatus();

// Title suffix for Core::UpdateTitle. Unused; status is shown on the window icon.
std::string GetTitleSuffix();

// Re-applies all registered freezes. Called once per frame from
// PatchEngine::ApplyFramePatches on the CPU thread, alongside cheat code application.
void ApplyFreezes(const Core::CPUThreadGuard& guard);

// Updates only the requested modifier set and leaves the other set unchanged.
bool SetControllerInversions(ControllerType type, u8 index, InversionFlags flags);
bool SetControllerSwaps(ControllerType type, u8 index, SwapFlags flags);
std::optional<ControllerModifiers> GetControllerModifiers(ControllerType type, u8 index);

void ApplyGameCubeControllerModifiers(u8 index, GCPadStatus& pad_status);
void ApplyWiimoteControllerModifiers(u8 index, WiimoteEmu::DesiredWiimoteState& state);
}  // namespace CrowdControl
