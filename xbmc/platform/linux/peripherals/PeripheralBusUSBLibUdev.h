/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "peripherals/bus/PeripheralBus.h"
#include "peripherals/devices/Peripheral.h"

#include <string>

struct udev;
struct udev_monitor;

namespace PERIPHERALS
{
  class CPeripherals;

  class CPeripheralBusUSB : public CPeripheralBus
  {
  public:
    explicit CPeripheralBusUSB(CPeripherals& manager);
    ~CPeripheralBusUSB(void) override;

    void Clear(void) override;

    /*!
     * @see PeripheralBus::PerformDeviceScan()
     */
    bool PerformDeviceScan(PeripheralScanResults &results) override;

  protected:
    static PeripheralType GetType(int iDeviceClass);

    void Process(void) override;
    bool WaitForUpdate(void);
    // Make a sleeping poll() in WaitForUpdate() return, so a stop request is seen at once
    // rather than when the poll timeout next expires.
    void WakeProcess();

    struct udev *        m_udev;
    struct udev_monitor *m_udevMon;
    // eventfd watched by WaitForUpdate() next to the udev monitor. Stopping the thread
    // signals it after requesting the stop; WaitForUpdate() drains it and checks m_bStop.
    int m_wakeFd{-1};
    // Subsystem of the last udev event; USB scans follow "usb", CEC scans follow usb/tty/cec.
    std::string m_lastSubsystem;
  };
}
