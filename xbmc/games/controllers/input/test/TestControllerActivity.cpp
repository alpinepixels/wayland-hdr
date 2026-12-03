/*
 *  Copyright (C) 2025 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "games/controllers/input/ControllerActivity.h"

#include "ServiceBroker.h"
#include "games/agents/input/AgentController.h"
#include "games/controllers/ControllerManager.h"
#include "input/InputManager.h"
#include "interfaces/AnnouncementManager.h"
#include "peripherals/Peripherals.h"
#include "peripherals/bus/PeripheralBus.h"
#include "peripherals/devices/Peripheral.h"

#include <memory>

#include <chrono>
#include <thread>

#include <gtest/gtest.h>

using namespace KODI;
using namespace GAME;
using namespace std::chrono_literals;

//
// Spec: Mouse motion should activate the controller and time out
//
TEST(TestControllerActivity, MouseMotionActivates)
{
  CControllerActivity activity;

  activity.OnMouseMotion("pointer", 5, 0);
  activity.OnInputFrame();

  EXPECT_FLOAT_EQ(activity.GetActivation(), 1.0f);

  // Sleep well beyond the 50ms motion timeout to ensure the value
  // resets even on sluggish systems
  std::this_thread::sleep_for(150ms);

  EXPECT_FLOAT_EQ(activity.GetActivation(), 0.0f);
}

//
// Spec: Activation should persist while a mouse button is held
//
TEST(TestControllerActivity, MotionPersistsWithButton)
{
  CControllerActivity activity;

  activity.OnMouseMotion("pointer", 1, 0);
  activity.OnMouseButtonPress("left_button");
  activity.OnInputFrame();

  EXPECT_FLOAT_EQ(activity.GetActivation(), 1.0f);

  // Holding a button should keep the controller active regardless
  // of the motion timeout. Sleep for a generous amount of time to
  // avoid timing issues on slow machines.
  std::this_thread::sleep_for(150ms);

  EXPECT_FLOAT_EQ(activity.GetActivation(), 1.0f);

  activity.OnMouseButtonRelease("left_button");

  EXPECT_FLOAT_EQ(activity.GetActivation(), 0.0f);
}

//
// Spec: Activation should persist with multiple held buttons
//
TEST(TestControllerActivity, MotionPersistsMultipleButtons)
{
  CControllerActivity activity;

  activity.OnMouseMotion("pointer", 2, 0);
  activity.OnMouseButtonPress("left_button");
  activity.OnMouseButtonPress("right_button");
  activity.OnInputFrame();

  EXPECT_FLOAT_EQ(activity.GetActivation(), 1.0f);

  // Long sleep to prove that held buttons keep the controller active
  // regardless of the mouse motion timeout.
  std::this_thread::sleep_for(150ms);
  EXPECT_FLOAT_EQ(activity.GetActivation(), 1.0f);

  activity.OnMouseButtonRelease("left_button");
  EXPECT_FLOAT_EQ(activity.GetActivation(), 1.0f);

  activity.OnMouseButtonRelease("right_button");
  EXPECT_FLOAT_EQ(activity.GetActivation(), 0.0f);
}

//
// Spec: Multiple pointers should be tracked independently
//
TEST(TestControllerActivity, MultiplePointers)
{
  CControllerActivity activity;

  activity.OnMouseMotion("pointer1", 1, 0);
  activity.OnInputFrame();
  EXPECT_FLOAT_EQ(activity.GetActivation(), 1.0f);

  // Short pause before moving the second pointer. Keep it tiny so we
  // don't inadvertently pass the motion timeout on slow systems.
  std::this_thread::sleep_for(5ms);
  activity.OnMouseMotion("pointer2", 1, 0);
  activity.OnInputFrame();

  // Verify activation immediately after the second pointer update to avoid
  // scheduler jitter causing intermittent timeout failures on CI.
  EXPECT_FLOAT_EQ(activity.GetActivation(), 1.0f);

  // Finally exceed the timeout so all pointer activity expires.
  std::this_thread::sleep_for(150ms);
  EXPECT_FLOAT_EQ(activity.GetActivation(), 0.0f);
}


namespace
{
class ScopedPeripheralAnnouncements
{
public:
  ScopedPeripheralAnnouncements()
    : m_previous(CServiceBroker::GetAnnouncementManager())
  {
    if (!m_previous)
      CServiceBroker::RegisterAnnouncementManager(
          std::make_shared<ANNOUNCEMENT::CAnnouncementManager>());
  }

  ~ScopedPeripheralAnnouncements()
  {
    if (!m_previous)
      CServiceBroker::UnregisterAnnouncementManager();
  }

private:
  std::shared_ptr<ANNOUNCEMENT::CAnnouncementManager> m_previous;
};

class RetirementProbeBus final : public PERIPHERALS::CPeripheralBus
{
public:
  explicit RetirementProbeBus(PERIPHERALS::CPeripherals& manager)
    : CPeripheralBus("RetirementProbeBus", manager,
                     PERIPHERALS::PERIPHERAL_BUS_APPLICATION)
  {
    m_bNeedsPolling = false;
  }

  void Attach(const PERIPHERALS::PeripheralPtr& peripheral)
  {
    m_peripherals.push_back(peripheral);
  }

protected:
  bool PerformDeviceScan(PERIPHERALS::PeripheralScanResults&) override
  {
    return true;
  }
};

class RetirementProbePeripheral final : public PERIPHERALS::CPeripheral
{
public:
  RetirementProbePeripheral(
      PERIPHERALS::CPeripherals& manager,
      const PERIPHERALS::PeripheralScanResult& result,
      PERIPHERALS::CPeripheralBus* bus,
      int& destroyed,
      int& removed)
    : CPeripheral(manager, result, bus),
      m_destroyed(destroyed),
      m_removed(removed)
  {
    m_strSettingsFile =
        "special://temp/peripheral-retirement-test.xml";
  }

  ~RetirementProbePeripheral() override
  {
    ++m_destroyed;
  }

  void AttachController()
  {
    m_controllerInput =
        std::make_unique<CAgentController>(shared_from_this());

    m_controllerInput->Initialize();
  }

  void OnDeviceRemoved() override
  {
    ++m_removed;
    CPeripheral::OnDeviceRemoved();
  }

private:
  int& m_destroyed;
  int& m_removed;
};
} // namespace

TEST(TestControllerActivity, BusRetirementBreaksControllerOwnershipCycle)
{
  ScopedPeripheralAnnouncements announcements;
  CInputManager inputManager;
  CControllerManager controllers(CServiceBroker::GetAddonMgr());
  PERIPHERALS::CPeripherals manager(inputManager, controllers);

  RetirementProbeBus bus(manager);

  int destroyed = 0;
  int physicallyRemoved = 0;

  PERIPHERALS::PeripheralScanResult result(
      PERIPHERALS::PERIPHERAL_BUS_APPLICATION);

  result.m_strLocation = "retirement-probe";
  result.m_strDeviceName = "Retirement probe";

  auto device = std::make_shared<RetirementProbePeripheral>(
      manager, result, &bus, destroyed, physicallyRemoved);

  device->AttachController();

  std::weak_ptr<RetirementProbePeripheral> witness = device;

  bus.Attach(device);
  device.reset();

  EXPECT_FALSE(witness.expired());
  EXPECT_EQ(bus.GetNumberOfPeripherals(), 1u);
  EXPECT_EQ(destroyed, 0);

  bus.Clear();

  EXPECT_EQ(bus.GetNumberOfPeripherals(), 0u);
  EXPECT_TRUE(witness.expired());
  EXPECT_EQ(destroyed, 1);

  // Terminal retirement must not falsely report physical
  // removal (which has device-specific side effects).
  EXPECT_EQ(physicallyRemoved, 0);

  // Clean up the deliberately constructed cycle if this
  // regression is run against an uncorrected implementation.
  if (auto retained = witness.lock())
    retained->OnDeviceRemoved();

  bus.Clear();
  EXPECT_EQ(destroyed, 1);
}
