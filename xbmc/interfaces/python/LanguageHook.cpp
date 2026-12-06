/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */


#include "LanguageHook.h"
#include "PythonFlightRecorder.h"

namespace PYFlight = KODI::PYTHON::FLIGHT;

#include "CallbackHandler.h"
#include "PyContext.h"
#include "ServiceBroker.h"
#include "XBPython.h"
#include "interfaces/legacy/AddonCallback.h"
#include "interfaces/legacy/AddonUtils.h"
#include "utils/log.h"

#include <mutex>

namespace XBMCAddon
{
  namespace Python
  {
    static AddonClass::Ref<PythonLanguageHook> instance;

    static CCriticalSection hooksMutex;
    static std::map<PyInterpreterState*,AddonClass::Ref<PythonLanguageHook> > hooks;

    // vtab instantiation
    PythonLanguageHook::~PythonLanguageHook()
    {
      XBMC_TRACE;
      XBMCAddon::LanguageHook::deallocating();
    }

    void PythonLanguageHook::MakePendingCalls()
    {
      XBMC_TRACE;
      PythonCallbackHandler::makePendingCalls();
    }

    std::optional<bool> PythonLanguageHook::WaitForMonitorAbort(
        CEvent& event, std::chrono::milliseconds timeout)
    {
      if (event.Signaled())
        return true;

      using Clock = std::chrono::steady_clock;
      const bool infinite = timeout == std::chrono::milliseconds::max();
      const auto deadline = infinite ? Clock::time_point::max() : Clock::now() + timeout;
      auto* state = PyThreadState_Get();
      // Match the same execution context as AcquireCallbackTarget, even
      // when the calling thread did not construct this Monitor.
      const auto owner = GetIfExists(state->interp);
      RetardedAsyncCallbackHandler::CallbackWait wake(owner.get(), state);
      XbmcThreads::CEventGroup events{&event, &wake.GetEvent()};

      while (true)
      {
        if (event.Signaled())
          return true;
        const auto now = Clock::now();
        if (!infinite && now >= deadline)
          return false;

        const auto remaining = infinite ? std::chrono::milliseconds::max()
                                        : std::chrono::ceil<std::chrono::milliseconds>(deadline - now);
        {
          DelayedCallGuard guard(this);
          events.wait(remaining);
        }

        if (event.Signaled())
          return true;
        // Dispatch only in the original Python thread with its GIL held.
        // The registration persists across dispatch so arrivals cannot be
        // lost. Undispatchable old queue entries do not re-arm the event.
        MakePendingCalls();
      }
    }

    bool PythonLanguageHook::WaitForSleep(std::chrono::milliseconds timeout)
    {
      auto* state = PyThreadState_Get();
      const auto owner = GetIfExists(state->interp);
      if (owner->m_interp != state->interp)
        return false;

      using Clock = std::chrono::steady_clock;
      const auto start = Clock::now();
      const auto maximum =
          std::chrono::duration_cast<std::chrono::milliseconds>(Clock::time_point::max() - start);
      const auto deadline = timeout >= maximum ? Clock::time_point::max() : start + timeout;
      const auto live = [&] {
        return owner->IsCallbackAdmissionOpen() && !owner->m_modalTermination.Signaled();
      };
      if (timeout <= std::chrono::milliseconds::zero() || !live())
        return true;

      // Register once for this exact interpreter and thread state. Registration
      // and callback publication share a lock, including already queued work.
      RetardedAsyncCallbackHandler::CallbackWait wake(owner.get(), state);
      XbmcThreads::CEventGroup events{&wake.GetEvent(), &owner->m_modalTermination};
      while (live())
      {
        const auto now = Clock::now();
        if (now >= deadline)
          break;

        const auto remaining = deadline == Clock::time_point::max()
                                   ? std::chrono::milliseconds::max()
                                   : std::chrono::ceil<std::chrono::milliseconds>(deadline - now);
        {
          DelayedCallGuard guard(this);
          events.wait(remaining);
        }

        // Termination is latched and published after the stop exception.
        // Never dispatch more callbacks once interpreter admission is closed.
        if (live())
          MakePendingCalls();
      }
      return true;
    }

    bool PythonLanguageHook::WaitForModal(CEvent& action,
                                          CEvent& shutdown,
                                          const std::function<bool()>& active)
    {
      auto* state = PyThreadState_Get();
      const auto owner = GetIfExists(state->interp);
      // External interpreters share the compatibility hook. They do not
      // have Kodi's exact interpreter termination contract.
      if (owner->m_interp != state->interp)
        return false;

      const auto live = [&] {
        return active() && !shutdown.Signaled() &&
               owner->IsCallbackAdmissionOpen() && !owner->m_modalTermination.Signaled();
      };
      if (!live())
        return true;

      // Dispatch already available callbacks before releasing the GIL.
      MakePendingCalls();
      if (!live())
        return true;

      // Keep registration across all dispatches: an undeliverable queued
      // callback can cause one initial wake, never continuous re-registration.
      RetardedAsyncCallbackHandler::CallbackWait wake(owner.get(), state);
      XbmcThreads::CEventGroup events{
          &action, &wake.GetEvent(), &shutdown, &owner->m_modalTermination};
      while (live())
      {
        {
          DelayedCallGuard guard(this);
          events.wait();
        }
        if (live())
          MakePendingCalls();
      }
      return true;
    }

    bool PythonLanguageHook::NotifyModalTermination(PyInterpreterState* interp)
    {
      AddonClass::Ref<PythonLanguageHook> owner;
      {
        std::unique_lock lock(hooksMutex);
        const auto it = hooks.find(interp);
        if (it == hooks.end())
          return false;
        owner = it->second;
      }
      owner->m_modalTermination.Set();
      return true;
    }

    void PythonLanguageHook::DelayedCallOpen()
    {
      XBMC_TRACE;
      PyGILLock::releaseGil();
    }

    void PythonLanguageHook::DelayedCallClose()
    {
      XBMC_TRACE;
      PyGILLock::acquireGil();
    }

    void PythonLanguageHook::RegisterMe()
    {
      XBMC_TRACE;
      PYFlight::Detail(PYFlight::Event::HookRegister, PYFlight::Encoded(this), PYFlight::Encoded(m_interp));
      AddonClass::Ref<PythonLanguageHook> replaced;
      {
        std::unique_lock lock(hooksMutex);
        auto& entry = hooks[m_interp];
        replaced = entry;
        entry = AddonClass::Ref<PythonLanguageHook>(this);
      }
    }

    void PythonLanguageHook::CloseCallbackAdmission()
    {
      XBMC_TRACE;
      PYFlight::Detail(PYFlight::Event::HookClose, PYFlight::Encoded(this), PYFlight::Encoded(m_interp));

      // Close first, then synchronize with queue insertion and
      // detach every pending message belonging to this hook.
      // No registered-object lock is held during queue cleanup.
      m_callbackAdmissionOpen.store(false);
      m_modalTermination.Set();
      RetardedAsyncCallbackHandler::ClearPendingCallsForOwner(this);
    }

    void PythonLanguageHook::UnregisterMe()
    {
      XBMC_TRACE;
      PYFlight::Detail(PYFlight::Event::HookUnregister, PYFlight::Encoded(this), PYFlight::Encoded(m_interp));
      AddonClass::Ref<PythonLanguageHook> retired;
      {
        std::unique_lock lock(hooksMutex);
        const auto iter = hooks.find(m_interp);
        if (iter != hooks.end() && iter->second.get() == this)
        {
          retired = iter->second;
          hooks.erase(iter);
        }
      }
    }

    static AddonClass::Ref<XBMCAddon::Python::PythonLanguageHook> g_languageHook;

    // Ok ... we're going to get it even if it doesn't exist. If it doesn't exist then
    // we're going to assume we're not in control of the interpreter. This (apparently)
    // can be the case. E.g. Libspotify manages to call into a script using a ctypes
    // extension but under the control of an Interpreter we know nothing about. In
    // cases like this we're going to use a global interpreter
    AddonClass::Ref<PythonLanguageHook> PythonLanguageHook::GetIfExists(PyInterpreterState* interp)
    {
      XBMC_TRACE;
      std::unique_lock lock(hooksMutex);
      std::map<PyInterpreterState*,AddonClass::Ref<PythonLanguageHook> >::iterator iter = hooks.find(interp);
      if (iter != hooks.end())
        return iter->second;

      // if we got here then we need to use the global one.
      if (g_languageHook.isNull())
        g_languageHook = new XBMCAddon::Python::PythonLanguageHook();

      return g_languageHook;
    }

    bool PythonLanguageHook::IsAddonClassInstanceRegistered(AddonClass* obj)
    {
      // Registry membership and hook ownership remain stable
      // throughout the traversal.
      std::unique_lock lock(hooksMutex);
      for (const auto& iter : hooks)
      {
        if (iter.second->HasRegisteredAddonClassInstance(obj))
          return true;
      }
      return false;
    }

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
    XBMCAddon::CallbackHandler* PythonLanguageHook::GetCallbackHandler()
    {
      XBMC_TRACE;
      return new PythonCallbackHandler(this);
    }

    String PythonLanguageHook::GetAddonId()
    {
      XBMC_TRACE;

      // Get a reference to the main module
      // and global dictionary
      PyObject* main_module = PyImport_AddModule("__main__");
      if (!main_module)
      {
        CLog::Log(LOGDEBUG, "PythonLanguageHook::{}: __main__ returns null", __FUNCTION__);
        return "";
      }
      PyObject* global_dict = PyModule_GetDict(main_module);
      // Extract a reference to the function "func_name"
      // from the global dictionary
      PyObject* pyid = PyDict_GetItemString(global_dict, "__xbmcaddonid__");
      if (pyid)
        return PyUnicode_AsUTF8(pyid);
      return "";
    }

    String PythonLanguageHook::GetAddonVersion()
    {
      XBMC_TRACE;
      // Get a reference to the main module
      // and global dictionary
      PyObject* main_module = PyImport_AddModule("__main__");
      if (!main_module)
      {
        CLog::Log(LOGDEBUG, "PythonLanguageHook::{}: __main__ returns null", __FUNCTION__);
        return "";
      }
      PyObject* global_dict = PyModule_GetDict(main_module);
      // Extract a reference to the function "func_name"
      // from the global dictionary
      PyObject* pyversion = PyDict_GetItemString(global_dict, "__xbmcapiversion__");
      if (pyversion)
        return PyUnicode_AsUTF8(pyversion);
      return "";
    }

    long PythonLanguageHook::GetInvokerId()
    {
      XBMC_TRACE;

      // Get a reference to the main module
      // and global dictionary
      PyObject* main_module = PyImport_AddModule("__main__");
      if (!main_module)
      {
        CLog::Log(LOGDEBUG, "PythonLanguageHook::{}: __main__ returns null", __FUNCTION__);
        return -1;
      }
      PyObject* global_dict = PyModule_GetDict(main_module);
      // Extract a reference to the function "func_name"
      // from the global dictionary
      PyObject* pyid = PyDict_GetItemString(global_dict, "__xbmcinvokerid__");
      if (pyid)
        return PyLong_AsLong(pyid);
      return -1;
    }

    void PythonLanguageHook::RegisterPlayerCallback(IPlayerCallback* player)
    {
      XBMC_TRACE;
      CServiceBroker::GetXBPython().RegisterPythonPlayerCallBack(player);
    }
    void PythonLanguageHook::UnregisterPlayerCallback(IPlayerCallback* player)
    {
      XBMC_TRACE;
      CServiceBroker::GetXBPython().UnregisterPythonPlayerCallBack(player);
    }
    void PythonLanguageHook::RegisterMonitorCallback(XBMCAddon::xbmc::Monitor* monitor)
    {
      XBMC_TRACE;
      CServiceBroker::GetXBPython().RegisterPythonMonitorCallBack(monitor);
    }
    void PythonLanguageHook::UnregisterMonitorCallback(XBMCAddon::xbmc::Monitor* monitor)
    {
      XBMC_TRACE;
      CServiceBroker::GetXBPython().UnregisterPythonMonitorCallBack(monitor);
    }

    bool PythonLanguageHook::WaitForEvent(CEvent& hEvent, unsigned int milliseconds)
    {
      XBMC_TRACE;
      return CServiceBroker::GetXBPython().WaitForEvent(hEvent, milliseconds);
    }

    void PythonLanguageHook::RegisterAddonClassInstance(AddonClass* obj)
    {
      XBMC_TRACE;
      std::unique_lock lock(*this);

      const auto [iter, inserted] = currentObjects.try_emplace(obj, 0);

      if (inserted)
        obj->Acquire();

      ++iter->second;
      PYFlight::Detail(PYFlight::Event::NativeRegister, PYFlight::Encoded(obj), PYFlight::Encoded(this), iter->second, inserted);
    }

    void PythonLanguageHook::UnregisterAddonClassInstance(AddonClass* obj)
    {
      XBMC_TRACE;
      bool removed = false;
      {
        std::unique_lock lock(*this);

        const auto iter = currentObjects.find(obj);

        if (iter != currentObjects.end())
        {
          --iter->second;
          PYFlight::Detail(PYFlight::Event::NativeUnregister, PYFlight::Encoded(obj), PYFlight::Encoded(this), iter->second);
          if (iter->second == 0)
          {
            currentObjects.erase(iter);
            removed = true;
          }
        }
      }

      // Transfer the registry's reference out of the collection
      // before releasing it. Destructors may enter other systems.
      if (removed)
        obj->Release();
    }

    AddonClass::Ref<AddonClass> PythonLanguageHook::AcquireRegisteredCallbackTarget(
        AddonClass* obj, const CallbackHandler* handler)
    {
      XBMC_TRACE;
      std::unique_lock lock(*this);

      // The raw address is used only as a lookup key until the
      // registry's existing strong ownership is established.
      if (!IsCallbackAdmissionOpen() ||
          !obj || !handler || !currentObjects.contains(obj))
        return {};

      if (obj->GetLanguageHook() != this)
        return {};

      // A reused object address must not qualify an old callback
      // belonging to a different per-object handler.
      const auto* callbackTarget = dynamic_cast<const AddonCallback*>(obj);
      if (!callbackTarget || !callbackTarget->HasCallbackHandler(handler))
        return {};

      // Acquire while the registry still owns the object.
      PYFlight::Detail(PYFlight::Event::CallbackTarget, PYFlight::Encoded(obj), PYFlight::Encoded(handler));
      return AddonClass::Ref<AddonClass>(obj);
    }

    bool PythonLanguageHook::HasRegisteredAddonClassInstance(AddonClass* obj)
    {
      XBMC_TRACE;
      std::unique_lock l(*this);
      return currentObjects.contains(obj);
    }
  }
}
