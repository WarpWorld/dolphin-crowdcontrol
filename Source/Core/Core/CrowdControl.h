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

#include "Common/CommonTypes.h"

namespace Core
{
class CPUThreadGuard;
class System;
}  // namespace Core

namespace CrowdControl
{
// Bump on breaking wire protocol changes.
constexpr u32 PROTOCOL_VERSION = 1;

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

// Controller modifiers, consumed by CSIDevice_GCController::GetData.
bool AreControlsInverted();
bool AreButtonsSwapped();
}  // namespace CrowdControl
