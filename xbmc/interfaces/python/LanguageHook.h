/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "interfaces/legacy/LanguageHook.h"
#include "threads/Event.h"

#include <atomic>
#include <cstddef>
#include <map>
#include <mutex>
#include <set>

#include <Python.h>

namespace XBMCAddon
{
  namespace Python
  {
    struct MutableInteger;

    /**
     * This class supplies the python specific functionality for
     *  plugging into the API. It's got a static only implementation
     *  and uses the singleton pattern for access.
     */
    class PythonLanguageHook : public XBMCAddon::LanguageHook
    {
      PyInterpreterState* m_interp;
      CCriticalSection crit;
      // One strong registry reference per object. The value
      // records outstanding registrations, not references.
      std::map<AddonClass*, std::size_t> currentObjects;
      std::atomic<bool> m_callbackAdmissionOpen{true};
      CEvent m_modalTermination{true}; // latched for this interpreter lifetime

      // This constructor is only used to instantiate the global LanguageHook
      inline PythonLanguageHook() : m_interp(NULL)  {  }

    public:

      inline explicit PythonLanguageHook(PyInterpreterState* interp) : m_interp(interp)  {  }
      ~PythonLanguageHook() override;

      void DelayedCallOpen() override;
      void DelayedCallClose() override;
      void MakePendingCalls() override;
      std::optional<bool> WaitForMonitorAbort(CEvent& event,
                                              std::chrono::milliseconds timeout) override;
      bool WaitForSleep(std::chrono::milliseconds timeout) override;
      bool WaitForModal(CEvent& action,
                        CEvent& shutdown,
                        const std::function<bool()>& active) override;

      // Never route an unknown interpreter's termination to the shared
      // compatibility hook. True means the exact registered owner was found.
      static bool NotifyModalTermination(PyInterpreterState* interp);

      /**
       * PythonCallbackHandler expects to be instantiated PER AddonClass instance
       *  that is to be used as a callback. This is why this cannot be instantiated
       *  once.
       *
       * There is an expectation that this method is called from the Python thread
       *  that instantiated an AddonClass that has the potential for a callback.
       *
       * See RetardedAsyncCallbackHandler for more details.
       * See PythonCallbackHandler for more details
       * See PythonCallbackHandler::PythonCallbackHandler for more details
       */
      XBMCAddon::CallbackHandler* GetCallbackHandler() override;

      String GetAddonId() override;
      String GetAddonVersion() override;
      long GetInvokerId() override;

      void RegisterPlayerCallback(IPlayerCallback* player) override;
      void UnregisterPlayerCallback(IPlayerCallback* player) override;
      void RegisterMonitorCallback(XBMCAddon::xbmc::Monitor* monitor) override;
      void UnregisterMonitorCallback(XBMCAddon::xbmc::Monitor* monitor) override;
      bool WaitForEvent(CEvent& hEvent, unsigned int milliseconds) override;

      static AddonClass::Ref<PythonLanguageHook> GetIfExists(PyInterpreterState* interp);
      static bool IsAddonClassInstanceRegistered(AddonClass* obj);

      void RegisterAddonClassInstance(AddonClass* obj);
      void UnregisterAddonClassInstance(AddonClass* obj);
      bool HasRegisteredAddonClassInstance(AddonClass* obj);

      AddonClass::Ref<AddonClass> AcquireRegisteredCallbackTarget(
          AddonClass* obj, const CallbackHandler* handler);
      inline bool HasRegisteredAddonClasses()
      {
        std::unique_lock l(*this);
        return !currentObjects.empty();
      }

      // The caller must retain the language hook lock while
      // inspecting the registered objects.
      const std::map<AddonClass*, std::size_t>& GetRegisteredAddonClasses() const
      {
        return currentObjects;
      }

      bool IsCallbackAdmissionOpen() const
      {
        return m_callbackAdmissionOpen.load();
      }

      // Permanent for this language hook's lifetime.
      // Does not retire its registered-object collection.
      void CloseCallbackAdmission();

      void UnregisterMe();
      void RegisterMe();
    };
  }
}

