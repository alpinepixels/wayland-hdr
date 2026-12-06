/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PeripheralBusUSBLibUdev.h"
#include "peripherals/Peripherals.h"
extern "C" {
#include <libudev.h>
}
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include "utils/log.h"

#ifndef USB_CLASS_PER_INTERFACE
#define USB_CLASS_PER_INTERFACE         0
#endif

#ifndef USB_CLASS_AUDIO
#define USB_CLASS_AUDIO                 1
#endif

#ifndef USB_CLASS_COMM
#define USB_CLASS_COMM                  2
#endif

#ifndef USB_CLASS_HID
#define USB_CLASS_HID                   3
#endif

#ifndef USB_CLASS_PHYSICAL
#define USB_CLASS_PHYSICAL              5
#endif

#ifndef USB_CLASS_PTP
#define USB_CLASS_PTP                   6
#endif

#ifndef USB_CLASS_PRINTER
#define USB_CLASS_PRINTER               7
#endif

#ifndef USB_CLASS_MASS_STORAGE
#define USB_CLASS_MASS_STORAGE          8
#endif

#ifndef USB_CLASS_HUB
#define USB_CLASS_HUB                   9
#endif

#ifndef USB_CLASS_DATA
#define USB_CLASS_DATA                  10
#endif

#ifndef USB_CLASS_APP_SPEC
#define USB_CLASS_APP_SPEC              0xfe
#endif

#ifndef USB_CLASS_VENDOR_SPEC
#define USB_CLASS_VENDOR_SPEC           0xff
#endif

using namespace PERIPHERALS;

CPeripheralBusUSB::CPeripheralBusUSB(CPeripherals& manager) :
    CPeripheralBus("PeripBusUSBUdev", manager, PERIPHERAL_BUS_USB)
{
  /* the Process() method in this class overrides the one in CPeripheralBus, so leave this set to true */
  m_bNeedsPolling = true;

  m_udev          = NULL;
  m_udevMon       = NULL;

  m_wakeFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  if (m_wakeFd < 0)
    CLog::Log(LOGWARNING, "{} - wake eventfd unavailable, stop waits for poll timeout",
              __FUNCTION__);
}

CPeripheralBusUSB::~CPeripheralBusUSB(void)
{
  StopThread(false);
  WakeProcess();
  StopThread(true);

  if (m_wakeFd >= 0)
    close(m_wakeFd);
  m_wakeFd = -1;
}

void CPeripheralBusUSB::WakeProcess()
{
  if (m_wakeFd < 0)
    return;
  const uint64_t wake = 1;
  if (write(m_wakeFd, &wake, sizeof(wake)) < 0)
  {
    // A saturated counter already holds a pending wake.
  }
}

bool CPeripheralBusUSB::PerformDeviceScan(PeripheralScanResults &results)
{
  // We don't want this one to be called from outside world
  assert(IsCurrentThread());

  struct udev_enumerate *enumerate;
  struct udev_list_entry *devices, *dev_list_entry;
  struct udev_device *dev(NULL), *parent(NULL);
  enumerate = udev_enumerate_new(m_udev);
  udev_enumerate_scan_devices(enumerate);
  devices = udev_enumerate_get_list_entry(enumerate);

  bool bContinue(true);
  std::string strPath, strClass;
  udev_list_entry_foreach(dev_list_entry, devices)
  {
    strPath = udev_list_entry_get_name(dev_list_entry);
    if (strPath.empty())
      bContinue = false;

    if (bContinue)
    {
      if (!(parent = udev_device_new_from_syspath(m_udev, strPath.c_str())))
        bContinue = false;
    }

    if (bContinue)
    {
      dev = udev_device_get_parent(parent);
      if (dev)
        dev = udev_device_get_parent(dev);
      if (!dev || !udev_device_get_sysattr_value(dev,"idVendor") || !udev_device_get_sysattr_value(dev, "idProduct"))
        bContinue = false;
    }

    if (bContinue)
    {
      strClass = udev_device_get_sysattr_value(dev, "bDeviceClass");
      if (strClass.empty())
        bContinue = false;
    }

    if (bContinue)
    {
      int iClass = PeripheralTypeTranslator::HexStringToInt(strClass.c_str());
      if (iClass == USB_CLASS_PER_INTERFACE)
      {
        //! @todo just assume this is a HID device for now, since the only devices that we're currently
        //!     interested in are HID devices
        iClass = USB_CLASS_HID;
      }

      PeripheralScanResult result(m_type);
      result.m_iVendorId   = PeripheralTypeTranslator::HexStringToInt(udev_device_get_sysattr_value(dev, "idVendor"));
      result.m_iProductId  = PeripheralTypeTranslator::HexStringToInt(udev_device_get_sysattr_value(dev, "idProduct"));
      result.m_type        = GetType(iClass);
      result.m_strLocation = udev_device_get_syspath(dev);
      result.m_iSequence   = GetNumberOfPeripheralsWithId(result.m_iVendorId, result.m_iProductId);
      if (!results.ContainsResult(result))
        results.m_results.push_back(result);
    }

    bContinue = true;
    if (parent)
    {
      /* unref the _parent_ device */
      udev_device_unref(parent);
      parent = NULL;
    }
  }
  /* Free the enumerator object */
  udev_enumerate_unref(enumerate);

  return true;
}

PeripheralType CPeripheralBusUSB::GetType(int iDeviceClass)
{
  switch (iDeviceClass)
  {
  case USB_CLASS_HID:
    return PERIPHERAL_HID;
  case USB_CLASS_COMM:
    return PERIPHERAL_NIC;
  case USB_CLASS_MASS_STORAGE:
    return PERIPHERAL_DISK;
  case USB_CLASS_PER_INTERFACE:
  case USB_CLASS_AUDIO:
  case USB_CLASS_PRINTER:
  case USB_CLASS_PTP:
  case USB_CLASS_HUB:
  case USB_CLASS_DATA:
  case USB_CLASS_VENDOR_SPEC:
  default:
    return PERIPHERAL_UNKNOWN;
  }
}

void CPeripheralBusUSB::Process(void)
{
  if (!(m_udev = udev_new()))
  {
    CLog::Log(LOGERROR, "{} - failed to allocate udev context", __FUNCTION__);
    return;
  }

  /* set up a devices monitor that listen for any device change */
  m_udevMon = udev_monitor_new_from_netlink(m_udev, "udev");

  /* filter to only receive usb events */
  if (udev_monitor_filter_add_match_subsystem_devtype(m_udevMon, "usb", nullptr) < 0)
  {
    CLog::Log(LOGERROR, "Could not limit filter on USB only");
  }
  // CEC adapters appear as USB serial (tty) or kernel CEC (cec) devices. Reporting those here
  // lets the CEC bus rescan only on hotplug instead of on a timer.
  udev_monitor_filter_add_match_subsystem_devtype(m_udevMon, "tty", nullptr);
  udev_monitor_filter_add_match_subsystem_devtype(m_udevMon, "cec", nullptr);

  CLog::Log(LOGDEBUG, "{} - initialised udev monitor", __FUNCTION__);

  udev_monitor_enable_receiving(m_udevMon);
  bool bUpdated(false);
  ScanForDevices();
  while (!m_bStop)
  {
    bUpdated = WaitForUpdate();
    if (bUpdated && !m_bStop)
    {
      if (m_lastSubsystem == "usb")
        ScanForDevices();
      if (m_lastSubsystem == "usb" || m_lastSubsystem == "tty" || m_lastSubsystem == "cec")
        m_manager.TriggerDeviceScan(PERIPHERAL_BUS_CEC);
    }
  }
  udev_monitor_unref(m_udevMon);
  udev_unref(m_udev);
}

void CPeripheralBusUSB::Clear(void)
{
  // Request the stop, wake poll(), then let the base class wait: without the wake the join
  // waits for the poll timeout on every shutdown.
  StopThread(false);
  WakeProcess();

  CPeripheralBus::Clear();
}

bool CPeripheralBusUSB::WaitForUpdate()
{
  int udevFd = udev_monitor_get_fd(m_udevMon);

  if (udevFd < 0)
  {
    CLog::Log(LOGERROR, "{} - get udev monitor", __FUNCTION__);
    return false;
  }

  /* poll for udev changes, or for a stop request on the wake eventfd */
  struct pollfd pollFds[2] = {};
  pollFds[0].fd = udevFd;
  pollFds[0].events = POLLIN;
  pollFds[1].fd = m_wakeFd;
  pollFds[1].events = POLLIN;
  const nfds_t pollCount = m_wakeFd >= 0 ? 2 : 1;
  while (!m_bStop)
  {
    pollFds[0].revents = 0;
    pollFds[1].revents = 0;
    // The wake eventfd delivers stop requests, so the wait needs no timeout; without it, keep
    // the bounded wait so a stop is still observed.
    const int iPollResult = poll(pollFds, pollCount, pollCount > 1 ? -1 : 100);
    if (iPollResult < 0)
    {
      if (errno == EINTR)
        continue;
      break;
    }
    if (iPollResult == 0)
      continue;

    if (pollCount > 1 && (pollFds[1].revents & POLLIN))
    {
      uint64_t drained = 0;
      if (read(m_wakeFd, &drained, sizeof(drained)) < 0)
      {
        // Nothing left to drain.
      }
    }

    // Any monitor readiness (an event, or an error the read below reports) leaves the wait as
    // before; a wake alone re-checks m_bStop.
    if (pollFds[0].revents != 0)
      break;
  }

  /* the thread is being stopped, so just return false */
  if (m_bStop)
    return false;

  /* we have to read the message from the queue, even though we're not actually using it */
  struct udev_device *dev = udev_monitor_receive_device(m_udevMon);
  if (dev)
  {
    const char* subsystem = udev_device_get_subsystem(dev);
    m_lastSubsystem = subsystem ? subsystem : "";
    udev_device_unref(dev);
  }
  else
  {
    CLog::Log(LOGERROR, "{} - failed to get device from udev_monitor_receive_device()",
              __FUNCTION__);
    Clear();
    return false;
  }

  return true;
}
