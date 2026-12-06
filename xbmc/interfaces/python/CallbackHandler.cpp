/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "CallbackHandler.h"
#include "PythonFlightRecorder.h"

namespace PYFlight = KODI::PYTHON::FLIGHT;

#include "LanguageHook.h"

namespace XBMCAddon
{
  namespace Python
  {
    /**
     * We are ASS-U-MEing that this construction is happening
     *  within the context of a Python call. This way we can
     *  store off the PyThreadState to later verify that we're
     *  handling callbacks in the appropriate thread.
     */
    PythonCallbackHandler::PythonCallbackHandler(PythonLanguageHook* owner)
      : m_owner(owner)
    {
      XBMC_TRACE;
      objectThreadState = PyThreadState_Get();
      PYFlight::Detail(PYFlight::Event::Audit, PYFlight::Encoded(this), PYFlight::Encoded(owner), 0, 0, "callback-handler-create");
    }

    PythonCallbackHandler::~PythonCallbackHandler()
    {
      PYFlight::Detail(PYFlight::Event::Audit, PYFlight::Encoded(this), PYFlight::Encoded(m_owner.get()), 0, 0, "callback-handler-destroy");
    }

    bool PythonCallbackHandler::IsCallbackAdmissionOpen() const
    {
      return m_owner.isNotNull() && m_owner->IsCallbackAdmissionOpen();
    }

    bool PythonCallbackHandler::BelongsToCallbackOwner(const void* owner) const
    {
      return m_owner.get() == owner;
    }

    bool PythonCallbackHandler::BelongsToCallbackThread(const void* owner,
                                                        const void* thread) const
    {
      return m_owner.get() == owner && objectThreadState == thread;
    }

    /**
     * Now we are answering the question as to whether or not we are in the
     *  PyThreadState that we were in when we started.
     */
    AddonClass::Ref<AddonClass> PythonCallbackHandler::AcquireCallbackTarget(
        AddonClass* obj)
    {
      XBMC_TRACE;
      if (!IsCallbackAdmissionOpen())
        return {};

      PyThreadState* state = PyThreadState_Get();
      if (objectThreadState != state)
        return {};

      const auto hook = PythonLanguageHook::GetIfExists(state->interp);
      if (hook.get() != m_owner.get())
        return {};

      return m_owner->AcquireRegisteredCallbackTarget(obj, this);
    }

    /**
     * For this method we expect the PyThreadState to be passed as the user
     *  data for the check.
     *
     * @todo This is a stupid way to get this information back to the handler.
     *  there should be a more language neutral means.
     */
    bool PythonCallbackHandler::shouldRemoveCallback(AddonClass* obj, void* threadState)
    {
      XBMC_TRACE;
      if (threadState == objectThreadState)
        return true;

      // we also want to remove the callback if the language hook no longer exists.
      //   this is a belt-and-suspenders cleanup mechanism
      return ! XBMCAddon::Python::PythonLanguageHook::IsAddonClassInstanceRegistered(obj);
    }
  }
}
