/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AppInboundProtocol.h"

#include "ServiceBroker.h"
#include "application/Application.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPowerHandling.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "input/InputManager.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "messaging/ApplicationMessenger.h"
#include "settings/AdvancedSettings.h"
#include "settings/DisplaySettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "threads/SingleLock.h"
#include "windowing/WinSystem.h"
#include "utils/FlightRecorder.h"

#include <cmath>

CAppInboundProtocol::CAppInboundProtocol(CApplication &app) : m_pApp(app)
{
}

bool CAppInboundProtocol::OnEvent(const XBMC_Event& newEvent)
{
  const bool recording = KODI::UTILS::FlightRecorderIsEnabled();
  const uint64_t inputIdentity = KODI::UTILS::CurrentFlightInputIdentity() != 0
                                     ? KODI::UTILS::CurrentFlightInputIdentity()
                                     : (recording ? KODI::UTILS::NextFlightDiagnosticIdentity() : 0);
  const uint64_t nowNs = recording ? KODI::UTILS::FlightRecorderMonotonicNowNs() : 0;
  const bool keyboardEvent = newEvent.type == XBMC_KEYDOWN || newEvent.type == XBMC_KEYUP;
  std::unique_lock lock(m_portSection);
  if (m_closed)
  {
    if (recording)
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::REJECT, 0,
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::APP_INPUT_QUEUED),
          {inputIdentity, 0, newEvent.type, nowNs, 1,
           keyboardEvent ? newEvent.key.keysym.scancode : 0,
           keyboardEvent ? static_cast<uint64_t>(newEvent.key.keysym.sym) : 0,
           keyboardEvent ? static_cast<uint64_t>(newEvent.key.keysym.unicode) : 0,
           keyboardEvent ? static_cast<uint64_t>(newEvent.key.keysym.mod) : 0, 0, 0, 0});
    return false;
  }
  const uint64_t repeatOrdinal = KODI::UTILS::CurrentFlightKeyRepeatOrdinal();
  m_portEvents.push_back({newEvent, inputIdentity, nowNs, repeatOrdinal});
  if (recording)
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::ADMIT, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::APP_INPUT_QUEUED),
        {inputIdentity, 0, newEvent.type, nowNs, m_portEvents.size(),
         keyboardEvent ? newEvent.key.keysym.scancode : 0,
         keyboardEvent ? static_cast<uint64_t>(newEvent.key.keysym.sym) : 0,
         keyboardEvent ? static_cast<uint64_t>(newEvent.key.keysym.unicode) : 0,
         keyboardEvent ? static_cast<uint64_t>(newEvent.key.keysym.mod) : 0, repeatOrdinal, 0, 0});
  lock.unlock();
  NotifyWorkAvailable(ApplicationWakeReason::APP_INPUT, inputIdentity);
  return true;
}

void CAppInboundProtocol::Close()
{
  {
    std::unique_lock lock(m_portSection);
    m_closed = true;
  }
  m_workAvailable.Close();
}

void CAppInboundProtocol::SetRenderGUI(bool renderGUI)
{
  auto& components = CServiceBroker::GetAppComponents();
  const auto appPower = components.GetComponent<CApplicationPowerHandling>();
  appPower->SetRenderGUI(renderGUI);
  NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
}

void CAppInboundProtocol::HandleEvents()
{
  std::unique_lock lock(m_portSection);
  while (!m_portEvents.empty())
  {
    auto queued = m_portEvents.front();
    m_portEvents.pop_front();
    CSingleExit lock(m_portSection);
    KODI::UTILS::FlightInputEventScope inputScope(queued.diagnosticIdentity,
                                                 queued.keyRepeatOrdinal);
    KODI::UTILS::FlightDiagnosticSpan inputSpan(
        KODI::UTILS::FlightGuiPathReason::APP_INPUT_CONSUMED,
        {queued.diagnosticIdentity, queued.event.type,
         KODI::UTILS::FlightRecorderIsEnabled()
             ? KODI::UTILS::FlightRecorderMonotonicNowNs() - queued.arrivalMonotonicNs
             : 0,
         (queued.event.type == XBMC_KEYDOWN || queued.event.type == XBMC_KEYUP)
             ? queued.event.key.keysym.scancode : 0,
         (queued.event.type == XBMC_KEYDOWN || queued.event.type == XBMC_KEYUP)
             ? static_cast<uint64_t>(queued.event.key.keysym.sym) : 0,
         (queued.event.type == XBMC_KEYDOWN || queued.event.type == XBMC_KEYUP)
             ? static_cast<uint64_t>(queued.event.key.keysym.unicode) : 0,
         (queued.event.type == XBMC_KEYDOWN || queued.event.type == XBMC_KEYUP)
             ? static_cast<uint64_t>(queued.event.key.keysym.mod) : 0,
         0, 0});
    auto& newEvent = queued.event;
    switch (newEvent.type)
    {
      case XBMC_QUIT:
        if (!m_pApp.m_bStop)
          CServiceBroker::GetAppMessenger()->PostMsg(TMSG_QUIT);
        break;
      case XBMC_VIDEORESIZE:
        if (CServiceBroker::GetGUI()->GetWindowManager().Initialized())
        {
          if (!CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_fullScreen)
          {
            CServiceBroker::GetWinSystem()->GetGfxContext().ApplyWindowResize(
                static_cast<int>(std::round(newEvent.resize.width * newEvent.resize.scale)),
                static_cast<int>(std::round(newEvent.resize.height * newEvent.resize.scale)));

            const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
            settings->SetInt(CSettings::SETTING_WINDOW_WIDTH, newEvent.resize.width);
            settings->SetInt(CSettings::SETTING_WINDOW_HEIGHT, newEvent.resize.height);
            settings->Save();
          }
          else
          {
            const auto& res_info = CDisplaySettings::GetInstance().GetResolutionInfo(RES_DESKTOP);
            CServiceBroker::GetWinSystem()->ForceFullScreen(res_info);
          }
        }
        break;
      case XBMC_VIDEOMOVE:
      {
        CServiceBroker::GetWinSystem()->OnMove(newEvent.move.x, newEvent.move.y);
      }
      break;
      case XBMC_MODECHANGE:
        CServiceBroker::GetWinSystem()->GetGfxContext().ApplyModeChange(newEvent.mode.res);
        break;
      case XBMC_SCREENCHANGE:
        CServiceBroker::GetWinSystem()->OnChangeScreen(newEvent.screen.screenIdx);
        break;
      case XBMC_USEREVENT:
        CServiceBroker::GetAppMessenger()->PostMsg(static_cast<uint32_t>(newEvent.user.code));
        break;
      case XBMC_SETFOCUS:
      {
        // Reset the screensaver
        const auto appPower = m_pApp.GetComponent<CApplicationPowerHandling>();
        appPower->ResetScreenSaver();
        appPower->WakeUpScreenSaverAndDPMS();
        // Send a mouse motion event with no dx,dy for getting the current guiitem selected
        m_pApp.OnAction(CAction(ACTION_MOUSE_MOVE, 0, static_cast<float>(newEvent.focus.x),
                                static_cast<float>(newEvent.focus.y), 0, 0));
        break;
      }
      default:
        CServiceBroker::GetInputManager().OnEvent(newEvent);
    }
  }
}
