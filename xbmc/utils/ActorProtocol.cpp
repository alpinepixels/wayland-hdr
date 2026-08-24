/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ActorProtocol.h"

#include "threads/Event.h"

#include <chrono>

#include <cstring>
#include <mutex>

using namespace Actor;

void Message::Release()
{
  bool skip;
  origin.Lock();
  skip = isSync ? !isSyncFini : false;
  isSyncFini = true;
  origin.Unlock();

  if (skip)
    return;

  // free data buffer
  if (data != buffer)
    delete [] data;

  payloadObj.reset();

  // delete event in case of sync message
  delete event;

  origin.ReturnMessage(this);
}

bool Message::Reply(int sig, void *data /* = NULL*/, size_t size /* = 0 */)
{
  if (!isSync)
  {
    if (isOut)
      return origin.SendInMessage(sig, data, size);
    else
      return origin.SendOutMessage(sig, data, size);
  }

  origin.Lock();

  if (!isSyncDetached)
  {
    Message *msg = origin.GetMessage();
    msg->signal = sig;
    msg->isOut = !isOut;
    replyMessage = msg;
    if (data)
    {
      if (size > sizeof(msg->buffer))
        msg->data = new uint8_t[size];
      else
        msg->data = msg->buffer;
      memcpy(msg->data, data, size);
    }
  }

  origin.Unlock();

  if (event)
    event->Set();

  return true;
}

Protocol::~Protocol()
{
  Message *msg;
  Purge();
  while (!freeMessageQueue.empty())
  {
    msg = freeMessageQueue.front();
    freeMessageQueue.pop();
    delete msg;
  }
}

Message *Protocol::GetMessage()
{
  Message *msg;

  std::unique_lock lock(criticalSection);

  if (!freeMessageQueue.empty())
  {
    msg = freeMessageQueue.front();
    freeMessageQueue.pop();
  }
  else
    msg = new Message(*this);

  msg->isSync = false;
  msg->isSyncFini = false;
  msg->isSyncDetached = false;
  msg->event = NULL;
  msg->data = NULL;
  msg->payloadSize = 0;
  msg->replyMessage = NULL;

  return msg;
}

void Protocol::ReturnMessage(Message *msg)
{
  std::unique_lock lock(criticalSection);

  freeMessageQueue.push(msg);
}

bool Protocol::SendOutMessage(int signal,
                              const void* data /* = NULL */,
                              size_t size /* = 0 */,
                              Message* outMsg /* = NULL */)
{
  Message *msg;
  if (outMsg)
    msg = outMsg;
  else
    msg = GetMessage();

  msg->signal = signal;
  msg->isOut = true;
  msg->payloadSize = data ? size : 0;

  if (data)
  {
    if (size > sizeof(msg->buffer))
      msg->data = new uint8_t[size];
    else
      msg->data = msg->buffer;
    memcpy(msg->data, data, size);
  }

  {
    std::unique_lock lock(criticalSection);
    outMessages.push(msg);
  }
  if (containerOutEvent)
    containerOutEvent->Set();

  return true;
}

bool Protocol::SendOutMessage(int signal, CPayloadWrapBase *payload, Message *outMsg)
{
  Message *msg;
  if (outMsg)
    msg = outMsg;
  else
    msg = GetMessage();

  msg->signal = signal;
  msg->isOut = true;

  msg->payloadObj.reset(payload);

  {
    std::unique_lock lock(criticalSection);
    outMessages.push(msg);
  }
  if (containerOutEvent)
    containerOutEvent->Set();

  return true;
}

bool Protocol::SendInMessage(int signal,
                             const void* data /* = NULL */,
                             size_t size /* = 0 */,
                             Message* outMsg /* = NULL */)
{
  Message *msg;
  if (outMsg)
    msg = outMsg;
  else
    msg = GetMessage();

  msg->signal = signal;
  msg->isOut = false;
  msg->payloadSize = data ? size : 0;

  if (data)
  {
    if (size > sizeof(msg->data))
      msg->data = new uint8_t[size];
    else
      msg->data = msg->buffer;
    memcpy(msg->data, data, size);
  }

  {
    std::unique_lock lock(criticalSection);
    inMessages.push(msg);
  }
  if (containerInEvent)
    containerInEvent->Set();

  return true;
}

bool Protocol::SendInMessage(int signal, CPayloadWrapBase *payload, Message *outMsg)
{
  Message *msg;
  if (outMsg)
    msg = outMsg;
  else
    msg = GetMessage();

  msg->signal = signal;
  msg->isOut = false;

  msg->payloadObj.reset(payload);

  {
    std::unique_lock lock(criticalSection);
    inMessages.push(msg);
  }
  if (containerInEvent)
    containerInEvent->Set();

  return true;
}

bool Protocol::SendOutMessageSync(int signal,
                                  Message** retMsg,
                                  std::chrono::milliseconds timeout,
                                  const void* data /* = NULL */,
                                  size_t size /* = 0 */)
{
  Message *msg = GetMessage();
  msg->isOut = true;
  msg->isSync = true;
  msg->event = new CEvent;
  msg->event->Reset();
  SendOutMessage(signal, data, size, msg);

  if (!msg->event->Wait(timeout))
  {
    const std::unique_lock lock(criticalSection);
    if (msg->replyMessage)
      *retMsg = msg->replyMessage;
    else
    {
      *retMsg = NULL;
      msg->isSyncDetached = true;
    }
  }
  else
    *retMsg = msg->replyMessage;

  msg->Release();

  if (*retMsg)
    return true;
  else
    return false;
}

bool Protocol::SendOutMessageSync(int signal,
                                  Message** retMsg,
                                  std::chrono::milliseconds timeout,
                                  CPayloadWrapBase* payload)
{
  Message *msg = GetMessage();
  msg->isOut = true;
  msg->isSync = true;
  msg->event = new CEvent;
  msg->event->Reset();
  SendOutMessage(signal, payload, msg);

  if (!msg->event->Wait(timeout))
  {
    const std::unique_lock lock(criticalSection);
    if (msg->replyMessage)
      *retMsg = msg->replyMessage;
    else
    {
      *retMsg = NULL;
      msg->isSyncDetached = true;
    }
  }
  else
    *retMsg = msg->replyMessage;

  msg->Release();

  if (*retMsg)
    return true;
  else
    return false;
}

SyncWaitResult Protocol::SendOutMessageSyncInterruptible(
    int signal,
    Message** retMsg,
    std::chrono::milliseconds timeout,
    CEvent& interruptEvent,
    const std::function<bool()>& interrupted,
    const void* data,
    size_t size)
{
  Message* msg = GetMessage();
  msg->isOut = true;
  msg->isSync = true;
  msg->event = new CEvent;
  msg->event->Reset();
  SendOutMessage(signal, data, size, msg);

  *retMsg = nullptr;

  const bool infinite = timeout < std::chrono::milliseconds::zero();
  const auto deadline =
      infinite ? std::chrono::steady_clock::time_point::max()
               : std::chrono::steady_clock::now() + timeout;

  SyncWaitResult result = SyncWaitResult::TIMED_OUT;

  {
    XbmcThreads::CEventGroup group{msg->event, &interruptEvent};

    for (;;)
    {
      // The event is only a wake edge. A generation-qualified predicate is
      // the actual interruption authority.
      const bool revokeBeforeWait = interrupted();

      {
        const std::unique_lock lock(criticalSection);

        // A reply already published under the same protocol lock wins the
        // reply-vs-revoke race.
        if (msg->replyMessage)
        {
          *retMsg = msg->replyMessage;
          result = SyncWaitResult::REPLIED;
          break;
        }

        if (revokeBeforeWait)
        {
          msg->isSyncDetached = true;
          result = SyncWaitResult::INTERRUPTED;
          break;
        }
      }

      CEvent* signaled = nullptr;

      if (infinite)
      {
        signaled = group.wait();
      }
      else
      {
        const auto now = std::chrono::steady_clock::now();

        if (now >= deadline)
        {
          const bool revokeAtDeadline = interrupted();
          const std::unique_lock lock(criticalSection);

          if (msg->replyMessage)
          {
            *retMsg = msg->replyMessage;
            result = SyncWaitResult::REPLIED;
          }
          else if (revokeAtDeadline)
          {
            msg->isSyncDetached = true;
            result = SyncWaitResult::INTERRUPTED;
          }
          else
          {
            msg->isSyncDetached = true;
            result = SyncWaitResult::TIMED_OUT;
          }

          break;
        }

        signaled = group.wait(deadline - now);
      }

      const bool revokeAfterWake = interrupted();

      {
        const std::unique_lock lock(criticalSection);

        if (msg->replyMessage)
        {
          *retMsg = msg->replyMessage;
          result = SyncWaitResult::REPLIED;
          break;
        }

        if (revokeAfterWake)
        {
          msg->isSyncDetached = true;
          result = SyncWaitResult::INTERRUPTED;
          break;
        }

        if (!signaled)
        {
          msg->isSyncDetached = true;
          result = SyncWaitResult::TIMED_OUT;
          break;
        }
      }

      // The external event may have been left signaled by an older generation.
      // If its predicate is false it grants no authority; simply continue
      // waiting for this request's reply or a current revocation.
    }

  }

  // First half of the ordinary synchronous two-party lifetime. If the
  // caller detached, receiver completion will perform the final Release().
  msg->Release();

  return result;
}


SyncWaitResult Protocol::SendOutMessageSyncInterruptible(
    int signal,
    Message** retMsg,
    std::chrono::milliseconds timeout,
    CEvent& interruptEvent,
    const std::function<bool()>& interrupted,
    CPayloadWrapBase* payload)
{
  Message* msg = GetMessage();
  msg->isOut = true;
  msg->isSync = true;
  msg->event = new CEvent;
  msg->event->Reset();
  SendOutMessage(signal, payload, msg);

  *retMsg = nullptr;

  const bool infinite = timeout < std::chrono::milliseconds::zero();
  const auto deadline =
      infinite ? std::chrono::steady_clock::time_point::max()
               : std::chrono::steady_clock::now() + timeout;

  SyncWaitResult result = SyncWaitResult::TIMED_OUT;

  {
    XbmcThreads::CEventGroup group{msg->event, &interruptEvent};

    for (;;)
    {
      const bool revokeBeforeWait = interrupted();

      {
        const std::unique_lock lock(criticalSection);

        if (msg->replyMessage)
        {
          *retMsg = msg->replyMessage;
          result = SyncWaitResult::REPLIED;
          break;
        }

        if (revokeBeforeWait)
        {
          msg->isSyncDetached = true;
          result = SyncWaitResult::INTERRUPTED;
          break;
        }
      }

      CEvent* signaled = nullptr;

      if (infinite)
      {
        signaled = group.wait();
      }
      else
      {
        const auto now = std::chrono::steady_clock::now();

        if (now >= deadline)
        {
          const bool revokeAtDeadline = interrupted();
          const std::unique_lock lock(criticalSection);

          if (msg->replyMessage)
          {
            *retMsg = msg->replyMessage;
            result = SyncWaitResult::REPLIED;
          }
          else if (revokeAtDeadline)
          {
            msg->isSyncDetached = true;
            result = SyncWaitResult::INTERRUPTED;
          }
          else
          {
            msg->isSyncDetached = true;
            result = SyncWaitResult::TIMED_OUT;
          }

          break;
        }

        signaled = group.wait(deadline - now);
      }

      const bool revokeAfterWake = interrupted();

      {
        const std::unique_lock lock(criticalSection);

        if (msg->replyMessage)
        {
          *retMsg = msg->replyMessage;
          result = SyncWaitResult::REPLIED;
          break;
        }

        if (revokeAfterWake)
        {
          msg->isSyncDetached = true;
          result = SyncWaitResult::INTERRUPTED;
          break;
        }

        if (!signaled)
        {
          msg->isSyncDetached = true;
          result = SyncWaitResult::TIMED_OUT;
          break;
        }
      }
    }

  }

  msg->Release();

  return result;
}


bool Protocol::ReceiveOutMessage(Message **msg)
{
  std::unique_lock lock(criticalSection);

  if (outMessages.empty() || outDefered)
    return false;

  *msg = outMessages.front();
  outMessages.pop();

  return true;
}

bool Protocol::ReceiveInMessage(Message **msg)
{
  std::unique_lock lock(criticalSection);

  if (inMessages.empty() || inDefered)
    return false;

  *msg = inMessages.front();
  inMessages.pop();

  return true;
}


void Protocol::Purge()
{
  Message *msg;

  while (ReceiveInMessage(&msg))
    msg->Release();

  while (ReceiveOutMessage(&msg))
    msg->Release();
}

void Protocol::PurgeIn(int signal)
{
  Message *msg;
  std::queue<Message*> msgs;

  std::unique_lock lock(criticalSection);

  while (!inMessages.empty())
  {
    msg = inMessages.front();
    inMessages.pop();
    if (msg->signal != signal)
      msgs.push(msg);
  }
  while (!msgs.empty())
  {
    msg = msgs.front();
    msgs.pop();
    inMessages.push(msg);
  }
}

void Protocol::PurgeOut(int signal)
{
  Message *msg;
  std::queue<Message*> msgs;

  std::unique_lock lock(criticalSection);

  while (!outMessages.empty())
  {
    msg = outMessages.front();
    outMessages.pop();
    if (msg->signal != signal)
      msgs.push(msg);
  }
  while (!msgs.empty())
  {
    msg = msgs.front();
    msgs.pop();
    outMessages.push(msg);
  }
}

size_t Protocol::PurgeIf(const std::function<bool(const Message&)>& predicate, int syncReplySignal)
{
  std::queue<Message*> removed;
  size_t count = 0;

  {
    std::unique_lock lock(criticalSection);
    const auto filter = [&](std::queue<Message*>& messages)
    {
      std::queue<Message*> retained;
      while (!messages.empty())
      {
        Message* message = messages.front();
        messages.pop();
        if (predicate(*message))
        {
          removed.push(message);
          ++count;
        }
        else
          retained.push(message);
      }
      messages.swap(retained);
    };

    filter(inMessages);
    filter(outMessages);
  }

  // Reply and release outside the queue lock. A synchronous sender owns the
  // first release; replying wakes it while the receiver-side release completes
  // the normal two-party ActorProtocol lifetime.
  while (!removed.empty())
  {
    Message* message = removed.front();
    removed.pop();
    if (message->isSync)
      message->Reply(syncReplySignal);
    message->Release();
  }

  return count;
}
