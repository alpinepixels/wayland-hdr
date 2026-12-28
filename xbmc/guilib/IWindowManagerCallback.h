/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>

/*!
\file IWindowManagerCallback.h
\brief
*/

/*!
 \ingroup winman
 \brief
 */
class IWindowManagerCallback
{
public:
  IWindowManagerCallback(void);
  virtual ~IWindowManagerCallback(void);

  virtual void FrameMove(bool processEvents, bool processGUI = true) = 0;
  virtual void Render() = 0;
  virtual void Process() = 0;
  virtual bool GetRenderGUI() const { return false; }

  //! A CGUIWindowManager::ProcessRenderLoop() pass (modal dialogs, blocking animations) has no
  //! owner loop of its own. BeginRenderLoopPass() is called before the pass's Process() and its
  //! token is handed to RenderLoopPassRender(), which renders and then waits for the same work
  //! the application owner loop waits for. processed is false for a render-only pass, which
  //! ran no Process() and so has no current GUI observation. The defaults keep the plain
  //! Render() behaviour.
  virtual uint64_t BeginRenderLoopPass() { return 0; }
  virtual void RenderLoopPassRender(uint64_t /*pass*/, bool /*processed*/) { Render(); }
};
