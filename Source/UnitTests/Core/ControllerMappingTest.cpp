// Copyright 2026 Dolphin Emulator Project / Warp World
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include "Core/CrowdControl.h"
#include "Core/HW/WiimoteEmu/DesiredWiimoteState.h"
#include "Core/HW/WiimoteEmu/Extension/Classic.h"
#include "Core/HW/WiimoteEmu/Extension/Nunchuk.h"
#include "InputCommon/GCPadStatus.h"

namespace
{
void ClearModifiers(CrowdControl::ControllerType type, u8 index)
{
  EXPECT_TRUE(CrowdControl::SetControllerInversions(type, index, CrowdControl::InversionFlags::None));
  EXPECT_TRUE(CrowdControl::SetControllerSwaps(type, index, CrowdControl::SwapFlags::None));
}
}  // namespace

TEST(ControllerMapping, RejectsUnsupportedFlagsAndIndices)
{
  EXPECT_FALSE(CrowdControl::SetControllerInversions(
      CrowdControl::ControllerType::WiiRemote, 0, CrowdControl::InversionFlags::MainStickX));
  EXPECT_FALSE(CrowdControl::SetControllerSwaps(
      CrowdControl::ControllerType::Nunchuk, 0, CrowdControl::SwapFlags::AB));
  EXPECT_FALSE(CrowdControl::SetControllerInversions(
      CrowdControl::ControllerType::GameCube, 4, CrowdControl::InversionFlags::None));
}

TEST(ControllerMapping, GameCubeModifiersArePerPortAndPreserveCenter)
{
  using namespace CrowdControl;
  ClearModifiers(ControllerType::GameCube, 0);
  ClearModifiers(ControllerType::GameCube, 1);
  ASSERT_TRUE(SetControllerInversions(
      ControllerType::GameCube, 0,
      InversionFlags::DPadHorizontal | InversionFlags::MainStickX));
  ASSERT_TRUE(SetControllerSwaps(ControllerType::GameCube, 0, SwapFlags::AB));

  GCPadStatus pad_status;
  pad_status.button = PAD_BUTTON_LEFT | PAD_BUTTON_A;
  pad_status.stickX = 200;
  pad_status.stickY = GCPadStatus::MAIN_STICK_CENTER_Y;
  pad_status.analogA = 40;
  pad_status.analogB = 10;
  ApplyGameCubeControllerModifiers(0, pad_status);

  EXPECT_FALSE(pad_status.button & PAD_BUTTON_LEFT);
  EXPECT_TRUE(pad_status.button & PAD_BUTTON_RIGHT);
  EXPECT_FALSE(pad_status.button & PAD_BUTTON_A);
  EXPECT_TRUE(pad_status.button & PAD_BUTTON_B);
  EXPECT_EQ(pad_status.stickX, 56);
  EXPECT_EQ(pad_status.stickY, GCPadStatus::MAIN_STICK_CENTER_Y);
  EXPECT_EQ(pad_status.analogA, 10);
  EXPECT_EQ(pad_status.analogB, 40);

  GCPadStatus other_port;
  other_port.stickX = 200;
  other_port.button = PAD_BUTTON_LEFT | PAD_BUTTON_A;
  ApplyGameCubeControllerModifiers(1, other_port);
  EXPECT_EQ(other_port.stickX, 200);
  EXPECT_TRUE(other_port.button & PAD_BUTTON_LEFT);
  EXPECT_TRUE(other_port.button & PAD_BUTTON_A);

  ClearModifiers(ControllerType::GameCube, 0);
  ClearModifiers(ControllerType::GameCube, 1);
}

TEST(ControllerMapping, WiiRemoteModifiersInvertDPadAndSwapButtons)
{
  using namespace CrowdControl;
  ClearModifiers(ControllerType::WiiRemote, 0);
  ASSERT_TRUE(SetControllerInversions(
      ControllerType::WiiRemote, 0,
      InversionFlags::DPadHorizontal | InversionFlags::DPadVertical));
  ASSERT_TRUE(SetControllerSwaps(
      ControllerType::WiiRemote, 0, SwapFlags::AB | SwapFlags::OneTwo));

  WiimoteEmu::DesiredWiimoteState state;
  state.buttons.left = 1;
  state.buttons.a = 1;
  state.buttons.one = 1;
  ApplyWiimoteControllerModifiers(0, state);

  EXPECT_FALSE(state.buttons.left);
  EXPECT_TRUE(state.buttons.right);
  EXPECT_FALSE(state.buttons.a);
  EXPECT_TRUE(state.buttons.b);
  EXPECT_FALSE(state.buttons.one);
  EXPECT_TRUE(state.buttons.two);

  ClearModifiers(ControllerType::WiiRemote, 0);
}

TEST(ControllerMapping, NunchukModifiersInvertStickAndSwapButtons)
{
  using namespace CrowdControl;
  ClearModifiers(ControllerType::Nunchuk, 0);
  ASSERT_TRUE(SetControllerInversions(
      ControllerType::Nunchuk, 0,
      InversionFlags::NunchukStickX | InversionFlags::NunchukStickY));
  ASSERT_TRUE(SetControllerSwaps(ControllerType::Nunchuk, 0, SwapFlags::CZ));

  WiimoteEmu::DesiredWiimoteState state;
  WiimoteEmu::Nunchuk::DataFormat nunchuk{};
  nunchuk.jx = 200;
  nunchuk.jy = 20;
  nunchuk.bt.c = 1;
  state.extension.data = nunchuk;
  ApplyWiimoteControllerModifiers(0, state);

  const auto& result = std::get<WiimoteEmu::Nunchuk::DataFormat>(state.extension.data);
  EXPECT_EQ(result.jx, 56);
  EXPECT_EQ(result.jy, 236);
  EXPECT_FALSE(result.bt.c);
  EXPECT_TRUE(result.bt.z);

  ClearModifiers(ControllerType::Nunchuk, 0);
}

TEST(ControllerMapping, ClassicModifiersCoverBothSticksDPadButtonsAndTriggers)
{
  using namespace CrowdControl;
  ClearModifiers(ControllerType::Classic, 0);
  ASSERT_TRUE(SetControllerInversions(
      ControllerType::Classic, 0,
      InversionFlags::DPadHorizontal | InversionFlags::LeftStickX |
          InversionFlags::RightStickY));
  ASSERT_TRUE(SetControllerSwaps(
      ControllerType::Classic, 0, SwapFlags::AB | SwapFlags::LR | SwapFlags::ZLZR));

  WiimoteEmu::DesiredWiimoteState state;
  WiimoteEmu::Classic::DataFormat classic{};
  classic.SetLeftStick({50, 10});
  classic.SetRightStick({20, 3});
  classic.SetLeftTrigger(4);
  classic.SetRightTrigger(20);
  classic.SetButtons(WiimoteEmu::Classic::BUTTON_A | WiimoteEmu::Classic::TRIGGER_L |
                     WiimoteEmu::Classic::PAD_LEFT | WiimoteEmu::Classic::BUTTON_ZL);
  state.extension.data = classic;
  ApplyWiimoteControllerModifiers(0, state);

  const auto& result = std::get<WiimoteEmu::Classic::DataFormat>(state.extension.data);
  EXPECT_EQ(result.GetLeftStick().value.x, 14);
  EXPECT_EQ(result.GetLeftStick().value.y, 10);
  EXPECT_EQ(result.GetRightStick().value.x, 20);
  EXPECT_EQ(result.GetRightStick().value.y, 29);
  EXPECT_EQ(result.GetLeftTrigger().value, 20);
  EXPECT_EQ(result.GetRightTrigger().value, 4);

  const u16 buttons = result.GetButtons();
  EXPECT_TRUE(buttons & WiimoteEmu::Classic::BUTTON_B);
  EXPECT_TRUE(buttons & WiimoteEmu::Classic::TRIGGER_R);
  EXPECT_TRUE(buttons & WiimoteEmu::Classic::PAD_RIGHT);
  EXPECT_TRUE(buttons & WiimoteEmu::Classic::BUTTON_ZR);
  EXPECT_FALSE(buttons & WiimoteEmu::Classic::BUTTON_A);
  EXPECT_FALSE(buttons & WiimoteEmu::Classic::TRIGGER_L);
  EXPECT_FALSE(buttons & WiimoteEmu::Classic::BUTTON_ZL);

  ClearModifiers(ControllerType::Classic, 0);
}
