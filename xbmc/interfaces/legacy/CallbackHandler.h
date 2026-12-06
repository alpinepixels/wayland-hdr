/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AddonClass.h"
#include "CallbackFunction.h"
#include "threads/Event.h"

namespace XBMCAddon
{
  /**
   * This is the abstraction representing different ways to handle
   *  the execution of callbacks. Different language bindings may
   *  have different requirements.
   */
  class CallbackHandler : public AddonClass
  {
  protected:
    inline CallbackHandler() = default;

  public:
    virtual void invokeCallback(Callback* cb) = 0;
  };

  /**
   * This class is primarily for Python support (hence the "Retarded"
   *  prefix). Python (et. al. Retarded languages) require that
   *  the context within which a callback executes is under the control
   *  of the language. Therefore, this handler is used to queue
   *  messages over to a language controlled thread for eventual
   *  execution.
   *
   * @todo Allow a cross thread synchronous execution.
   * Fix the stupid means of calling the clearPendingCalls by passing
   *  userData which is specific to the handler/language type.
   */
  class RetardedAsyncCallbackHandler : public CallbackHandler
  {
  protected:
    inline RetardedAsyncCallbackHandler() = default;
  public:

    ~RetardedAsyncCallbackHandler() override;

    void invokeCallback(Callback* cb) override;
    static void makePendingCalls();
    static void clearPendingCalls(void* userData);
    static void ClearPendingCallsForOwner(const void* owner);

    // A wait registration is scoped to one native wait call. The queue
    // publishes wakeups only for the matching language owner and thread.
    class CallbackWait
    {
    public:
      CallbackWait(const void* owner, const void* thread);
      ~CallbackWait();
      CallbackWait(const CallbackWait&) = delete;
      CallbackWait& operator=(const CallbackWait&) = delete;
      CEvent& GetEvent() { return m_event; }

    private:
      friend class RetardedAsyncCallbackHandler;
      bool Matches(const RetardedAsyncCallbackHandler& handler) const;
      const void* const m_owner;
      const void* const m_thread;
      CEvent m_event;
    };

    virtual bool BelongsToCallbackThread(const void*, const void*) const
    {
      return false;
    }

    virtual bool IsCallbackAdmissionOpen() const { return true; }
    virtual bool BelongsToCallbackOwner(const void* owner) const
    {
      return false;
    }

    // Return an owned target only when callback execution is
    // permitted in the current language execution context.
    virtual AddonClass::Ref<AddonClass> AcquireCallbackTarget(AddonClass* obj) = 0;
    virtual bool shouldRemoveCallback(AddonClass* obj, void* userData) = 0;
  };

}
