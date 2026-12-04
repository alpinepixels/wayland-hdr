/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "CallbackHandler.h"

#ifdef HAS_PYTHON
#include "interfaces/python/PythonFlightRecorder.h"
namespace PYFlight = KODI::PYTHON::FLIGHT;
#endif

#include "AddonUtils.h"
#include "commons/Exception.h"
#include "utils/log.h"

#include <algorithm>
#include <mutex>
#include <vector>

namespace XBMCAddon
{
  class AsyncCallbackMessage : public AddonClass
  {
  public:
    AddonClass::Ref<Callback> cb;
    AddonClass::Ref<RetardedAsyncCallbackHandler> handler;
    AsyncCallbackMessage(Callback* _cb, RetardedAsyncCallbackHandler* _handler) :
      cb(_cb), handler(_handler) { XBMC_TRACE; }
  };

  //********************************************************************
  // This holds the callback messages which will be executed. It doesn't
  //  seem to work correctly with the Ref object so we'll go with Ref*'s
  typedef std::vector<AddonClass::Ref<AsyncCallbackMessage> > CallbackQueue;
  //********************************************************************

  static CCriticalSection critSection;
  static CallbackQueue g_callQueue;
  static std::vector<RetardedAsyncCallbackHandler::CallbackWait*> g_callbackWaits;

  RetardedAsyncCallbackHandler::CallbackWait::CallbackWait(const void* owner, const void* thread)
    : m_owner(owner), m_thread(thread)
  {
    std::unique_lock lock(critSection);
    // Inspect already queued work and register under the same lock used
    // for publication, so there is no check-to-sleep gap.
    if (std::any_of(g_callQueue.begin(), g_callQueue.end(),
                    [this](const auto& message) { return Matches(*message->handler.get()); }))
      m_event.Set();
    g_callbackWaits.push_back(this);
  }

  RetardedAsyncCallbackHandler::CallbackWait::~CallbackWait()
  {
    std::unique_lock lock(critSection);
    std::erase(g_callbackWaits, this);
  }

  bool RetardedAsyncCallbackHandler::CallbackWait::Matches(
      const RetardedAsyncCallbackHandler& handler) const
  {
    return handler.IsCallbackAdmissionOpen() &&
           handler.BelongsToCallbackThread(m_owner, m_thread);
  }

  void RetardedAsyncCallbackHandler::invokeCallback(Callback* cb)
  {
    XBMC_TRACE;
    // Retain incoming ownership before checking admission.
    // Rejection and insertion failure must release the callback
    // outside the queue's critical section.
    AddonClass::Ref<Callback> pending(cb);
    if (pending.isNull())
      return;

    {
      std::unique_lock lock(critSection);
      if (IsCallbackAdmissionOpen())
      {
        g_callQueue.push_back(new AsyncCallbackMessage(pending.get(), this));
        for (auto* waiter : g_callbackWaits)
        {
          if (waiter->Matches(*this))
            waiter->GetEvent().Set();
        }
#ifdef HAS_PYTHON
        PYFlight::Detail(PYFlight::Event::CallbackQueue, PYFlight::Encoded(g_callQueue.back().get()),
                         PYFlight::Encoded(this), g_callQueue.size());
#endif
      }
#ifdef HAS_PYTHON
      else
        PYFlight::Detail(PYFlight::Event::CallbackCancel, PYFlight::Encoded(pending.get()),
                         PYFlight::Encoded(this), 0, 0, "rejected");
#endif
    }
  }

  // Queued messages own their handler references.
  // Final handler release must not re-enter the owning queue,
  // including during destruction of the queue itself.
  RetardedAsyncCallbackHandler::~RetardedAsyncCallbackHandler() = default;

  void RetardedAsyncCallbackHandler::makePendingCalls()
  {
    XBMC_TRACE;
    std::unique_lock lock(critSection);
    CallbackQueue::iterator iter = g_callQueue.begin();
    while (iter != g_callQueue.end())
    {
      AddonClass::Ref<AsyncCallbackMessage> p(*iter);

      // Selection must acquire target ownership while the
      // language-specific registration protection is held.
      if (!p->handler->IsCallbackAdmissionOpen())
      {
        ++iter;
        continue;
      }

      auto ref = p->handler->AcquireCallbackTarget(p->cb->getObject());
      if (ref.isNotNull())
      {
        // remove it from the queue. No matter what we're done with
        //  this. Even if it doesn't execute for some reason.
#ifdef HAS_PYTHON
        PYFlight::Detail(PYFlight::Event::CallbackDispatch, PYFlight::Encoded(p.get()),
                         PYFlight::Encoded(p->handler.get()), g_callQueue.size());
#endif
        g_callQueue.erase(iter);

        // we need to release the critSection lock prior to grabbing the
        //  lock on the object. Not doing so results in deadlocks. We no
        //  longer are accessing the g_callQueue so it's fine to do this now
        {
          XBMCAddonUtils::InvertSingleLockGuard unlock(lock);

          // make sure the object is not deallocating

          // we need to grab the object lock to see if the object of the call
          //  is deallocating. holding this lock should prevent it from
          //  deallocating during the execution of this call.
#ifdef ENABLE_XBMC_TRACE_API
          CLog::Log(LOGDEBUG, "{}NEWADDON executing callback 0x{:x}", _tg.getSpaces(),
                    (long)(p->cb.get()));
#endif
          std::unique_lock lock2(*ref.get());
          if (!ref->isDeallocating() &&
              p->handler->IsCallbackAdmissionOpen())
          {
            try
            {
              // need to make the call
#ifdef HAS_PYTHON
              PYFlight::Detail(PYFlight::Event::CallbackDispatch, PYFlight::Encoded(p.get()),
                               PYFlight::Encoded(p->handler.get()), 0, 1, "execute");
#endif
              p->cb->executeCallback();
            }
            catch (XbmcCommons::Exception& e) { e.LogThrowMessage(); }
            catch (...)
            {
              CLog::Log(LOGERROR, "Unknown exception while executing callback {:#x}",
                        reinterpret_cast<int64_t>(p->cb.get()));
            }
          }

          // Release object and message ownership while the
          // queue mutex remains unlocked.
          lock2.unlock();
          ref.reset();
          p.reset();
        }

        // since the state of the iterator may have been corrupted by
        //  the changing state of the list from another thread during
        //  the releasing of the lock in the immediately preceding
        //  codeblock, we need to reset it before continuing the loop
        iter = g_callQueue.begin();
      }
      else // if we're not in the right thread for this callback...
        ++iter;
    }
  }

  template<typename Predicate>
  static void RemovePendingCalls(Predicate matches)
  {
    XBMC_TRACE;

    // Keep cancelled messages alive until queue mutation is
    // complete and the queue mutex has been released.
    CallbackQueue retired;
    std::unique_lock lock(critSection);
    CallbackQueue::iterator iter = g_callQueue.begin();
    while (iter != g_callQueue.end())
    {
      AddonClass::Ref<AsyncCallbackMessage> p(*iter);

      if (matches(*p.get()))
      {
#ifdef ENABLE_XBMC_TRACE_API
        CLog::Log(LOGDEBUG,
                  "{}NEWADDON removing callback 0x{:x} from queue",
                  _tg.getSpaces(), (long)(p->cb.get()));
#endif
#ifdef HAS_PYTHON
        PYFlight::Detail(PYFlight::Event::CallbackCancel, PYFlight::Encoded(p.get()),
                         PYFlight::Encoded(p->handler.get()), g_callQueue.size(), 1, "removed");
#endif
        retired.push_back(p);
        iter = g_callQueue.erase(iter);
      }
      else
        ++iter;
    }

    lock.unlock();
    retired.clear();
  }

  void RetardedAsyncCallbackHandler::clearPendingCalls(void* userData)
  {
    RemovePendingCalls(
        [userData](const AsyncCallbackMessage& message)
        {
          return message.handler->shouldRemoveCallback(
              message.cb->getObject(), userData);
        });
  }

  void RetardedAsyncCallbackHandler::ClearPendingCallsForOwner(const void* owner)
  {
    RemovePendingCalls(
        [owner](const AsyncCallbackMessage& message)
        {
          return message.handler->BelongsToCallbackOwner(owner);
        });
  }
}

