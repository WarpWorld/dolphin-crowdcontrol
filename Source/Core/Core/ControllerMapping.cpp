// Copyright 2026 Dolphin Emulator Project / Warp World
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/CrowdControl.h"

#include <algorithm>
#include <utility>

#include "Core/HW/WiimoteEmu/DesiredWiimoteState.h"
#include "Core/HW/WiimoteEmu/Extension/Classic.h"
#include "Core/HW/WiimoteEmu/Extension/Nunchuk.h"
#include "InputCommon/GCPadStatus.h"

namespace CrowdControl
{
namespace
{
template <typename Flags>
bool HasFlag(Flags flags, Flags flag)
{
  return (static_cast<u32>(flags) & static_cast<u32>(flag)) != 0;
}

void InvertAxis(u8& value, u8 center, u8 maximum)
{
  value = static_cast<u8>(std::clamp(2 * static_cast<int>(center) - static_cast<int>(value), 0,
                                     static_cast<int>(maximum)));
}

void SwapBits(u16& value, u16 first_mask, u16 second_mask)
{
  const bool first = (value & first_mask) != 0;
  const bool second = (value & second_mask) != 0;
  value &= ~(first_mask | second_mask);
  if (first)
    value |= second_mask;
  if (second)
    value |= first_mask;
}

void ApplyDPadInversions(u16& buttons, InversionFlags inversions, u16 left, u16 right, u16 up,
                         u16 down)
{
  if (HasFlag(inversions, InversionFlags::DPadHorizontal))
    SwapBits(buttons, left, right);
  if (HasFlag(inversions, InversionFlags::DPadVertical))
    SwapBits(buttons, up, down);
}

void ApplyWiiDPadInversions(WiimoteCommon::ButtonData& buttons, InversionFlags inversions)
{
  if (HasFlag(inversions, InversionFlags::DPadHorizontal))
  {
    const bool left = buttons.left;
    buttons.left = buttons.right;
    buttons.right = left;
  }
  if (HasFlag(inversions, InversionFlags::DPadVertical))
  {
    const bool up = buttons.up;
    buttons.up = buttons.down;
    buttons.down = up;
  }
}
}  // namespace

void ApplyGameCubeControllerModifiers(u8 index, GCPadStatus& pad_status)
{
  const auto modifiers = GetControllerModifiers(ControllerType::GameCube, index);
  if (!modifiers)
    return;

  const InversionFlags inversions = modifiers->inversions;
  const SwapFlags swaps = modifiers->swaps;

  ApplyDPadInversions(pad_status.button, inversions, PAD_BUTTON_LEFT, PAD_BUTTON_RIGHT,
                      PAD_BUTTON_UP, PAD_BUTTON_DOWN);

  if (HasFlag(inversions, InversionFlags::MainStickX))
    InvertAxis(pad_status.stickX, GCPadStatus::MAIN_STICK_CENTER_X, 0xff);
  if (HasFlag(inversions, InversionFlags::MainStickY))
    InvertAxis(pad_status.stickY, GCPadStatus::MAIN_STICK_CENTER_Y, 0xff);
  if (HasFlag(inversions, InversionFlags::CStickX))
    InvertAxis(pad_status.substickX, GCPadStatus::C_STICK_CENTER_X, 0xff);
  if (HasFlag(inversions, InversionFlags::CStickY))
    InvertAxis(pad_status.substickY, GCPadStatus::C_STICK_CENTER_Y, 0xff);

  if (HasFlag(swaps, SwapFlags::AB))
  {
    SwapBits(pad_status.button, PAD_BUTTON_A, PAD_BUTTON_B);
    std::swap(pad_status.analogA, pad_status.analogB);
  }
  if (HasFlag(swaps, SwapFlags::XY))
    SwapBits(pad_status.button, PAD_BUTTON_X, PAD_BUTTON_Y);
  if (HasFlag(swaps, SwapFlags::LR))
  {
    SwapBits(pad_status.button, PAD_TRIGGER_L, PAD_TRIGGER_R);
    std::swap(pad_status.triggerLeft, pad_status.triggerRight);
  }
}

void ApplyWiimoteControllerModifiers(u8 index, WiimoteEmu::DesiredWiimoteState& state)
{
  const auto remote_modifiers = GetControllerModifiers(ControllerType::WiiRemote, index);
  if (remote_modifiers)
  {
    ApplyWiiDPadInversions(state.buttons, remote_modifiers->inversions);

    if (HasFlag(remote_modifiers->swaps, SwapFlags::AB))
    {
      const bool a = state.buttons.a;
      state.buttons.a = state.buttons.b;
      state.buttons.b = a;
    }
    if (HasFlag(remote_modifiers->swaps, SwapFlags::OneTwo))
    {
      const bool one = state.buttons.one;
      state.buttons.one = state.buttons.two;
      state.buttons.two = one;
    }
    if (HasFlag(remote_modifiers->swaps, SwapFlags::PlusMinus))
    {
      const bool plus = state.buttons.plus;
      state.buttons.plus = state.buttons.minus;
      state.buttons.minus = plus;
    }
  }

  if (auto* nunchuk = std::get_if<WiimoteEmu::Nunchuk::DataFormat>(&state.extension.data))
  {
    const auto modifiers = GetControllerModifiers(ControllerType::Nunchuk, index);
    if (!modifiers)
      return;

    if (HasFlag(modifiers->inversions, InversionFlags::NunchukStickX))
      InvertAxis(nunchuk->jx, WiimoteEmu::Nunchuk::STICK_CENTER, 0xff);
    if (HasFlag(modifiers->inversions, InversionFlags::NunchukStickY))
      InvertAxis(nunchuk->jy, WiimoteEmu::Nunchuk::STICK_CENTER, 0xff);
    if (HasFlag(modifiers->swaps, SwapFlags::CZ))
    {
      const bool c = nunchuk->bt.c;
      nunchuk->bt.c = nunchuk->bt.z;
      nunchuk->bt.z = c;
    }
    return;
  }

  if (auto* classic = std::get_if<WiimoteEmu::Classic::DataFormat>(&state.extension.data))
  {
    const auto modifiers = GetControllerModifiers(ControllerType::Classic, index);
    if (!modifiers)
      return;

    const InversionFlags inversions = modifiers->inversions;
    if (HasFlag(inversions, InversionFlags::LeftStickX) ||
        HasFlag(inversions, InversionFlags::LeftStickY))
    {
      auto stick = classic->GetLeftStick().value;
      if (HasFlag(inversions, InversionFlags::LeftStickX))
        InvertAxis(stick.x, WiimoteEmu::Classic::LEFT_STICK_CENTER,
                   WiimoteEmu::Classic::LEFT_STICK_RANGE);
      if (HasFlag(inversions, InversionFlags::LeftStickY))
        InvertAxis(stick.y, WiimoteEmu::Classic::LEFT_STICK_CENTER,
                   WiimoteEmu::Classic::LEFT_STICK_RANGE);
      classic->SetLeftStick(stick);
    }
    if (HasFlag(inversions, InversionFlags::RightStickX) ||
        HasFlag(inversions, InversionFlags::RightStickY))
    {
      auto stick = classic->GetRightStick().value;
      if (HasFlag(inversions, InversionFlags::RightStickX))
        InvertAxis(stick.x, WiimoteEmu::Classic::RIGHT_STICK_CENTER,
                   WiimoteEmu::Classic::RIGHT_STICK_RANGE);
      if (HasFlag(inversions, InversionFlags::RightStickY))
        InvertAxis(stick.y, WiimoteEmu::Classic::RIGHT_STICK_CENTER,
                   WiimoteEmu::Classic::RIGHT_STICK_RANGE);
      classic->SetRightStick(stick);
    }

    u16 buttons = classic->GetButtons();
    ApplyDPadInversions(buttons, inversions, WiimoteEmu::Classic::PAD_LEFT,
                        WiimoteEmu::Classic::PAD_RIGHT, WiimoteEmu::Classic::PAD_UP,
                        WiimoteEmu::Classic::PAD_DOWN);

    const SwapFlags swaps = modifiers->swaps;
    if (HasFlag(swaps, SwapFlags::AB))
      SwapBits(buttons, WiimoteEmu::Classic::BUTTON_A, WiimoteEmu::Classic::BUTTON_B);
    if (HasFlag(swaps, SwapFlags::XY))
      SwapBits(buttons, WiimoteEmu::Classic::BUTTON_X, WiimoteEmu::Classic::BUTTON_Y);
    if (HasFlag(swaps, SwapFlags::LR))
    {
      SwapBits(buttons, WiimoteEmu::Classic::TRIGGER_L, WiimoteEmu::Classic::TRIGGER_R);
      const u8 left = classic->GetLeftTrigger().value;
      classic->SetLeftTrigger(classic->GetRightTrigger().value);
      classic->SetRightTrigger(left);
    }
    if (HasFlag(swaps, SwapFlags::PlusMinus))
      SwapBits(buttons, WiimoteEmu::Classic::BUTTON_PLUS, WiimoteEmu::Classic::BUTTON_MINUS);
    if (HasFlag(swaps, SwapFlags::ZLZR))
      SwapBits(buttons, WiimoteEmu::Classic::BUTTON_ZL, WiimoteEmu::Classic::BUTTON_ZR);
    classic->SetButtons(buttons);
  }
}
}  // namespace CrowdControl
