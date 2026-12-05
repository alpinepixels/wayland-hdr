/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Implementations are externally owned. Owners unregister before destruction;
// RemoveMsgTarget revokes registration and waits for callbacks in flight on
// other threads. A reentrant unregister may return while the current OnMessage
// stack is still unwinding, so an owner must not destroy a different active
// target that is suspended on that same stack.
/*!
\file IMsgTargetCallback.h
\brief
*/

#include "GUIMessage.h"

/*!
 \ingroup winman
 \brief
 */
class IMsgTargetCallback
{
public:
  virtual bool OnMessage(CGUIMessage& message) = 0;
  virtual ~IMsgTargetCallback() = default;
};
