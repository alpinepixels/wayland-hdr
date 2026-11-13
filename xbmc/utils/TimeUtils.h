/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <stdint.h>
#include <string>
#include <time.h>

class CDateTime;

int64_t CurrentHostCounter(void);
int64_t CurrentHostFrequency(void);

class CTimeUtils
{
public:
  
  /*!
   * @brief Update the time frame
   * @note Not threadsafe
   */
  static void UpdateFrameTime(bool flip);
  
  /*!
   * @brief Returns the frame time in MS
   * @note Not threadsafe
   */
  static unsigned int GetFrameTime();

  /*!
   * @brief The frame time UpdateFrameTime() moves to: the first whole refresh step at or after
   * nowNs, counted in nanoseconds from frameTimeNs so that a refresh that is not a whole number of
   * milliseconds accumulates no error.
   */
  static int64_t NextFrameTimeNs(int64_t frameTimeNs, int64_t nowNs, int64_t stepNs);

  /*!
   * @brief The frame time of a render pass: the centre of the cluster of passes it belongs to.
   * Passes for one refresh run around a typical phase, meanPhaseNs after its vblank; the pass
   * maps to that phase in its own refresh, so all passes of a refresh share one time and
   * consecutive refreshes differ by exactly one refresh. The boundary between refreshes is half
   * a refresh from where passes run.
   */
  static int64_t PassClusterTimeNs(int64_t nowNs,
                                   int64_t sinceVblankNs,
                                   int64_t refreshNs,
                                   int64_t meanPhaseNs);

  static CDateTime GetLocalTime(time_t time);
  
  /*!
   * @brief Returns a time string without seconds, i.e: HH:MM
   * @param hhmmss Time string in the format HH:MM:SS
  */
  static std::string WithoutSeconds(const std::string& hhmmss);

private:
  static unsigned int frameTime;
  static int64_t frameTimeNs;
  //! Running circular mean of the render-pass phase within the refresh.
  static double passPhaseCos;
  static double passPhaseSin;
  static bool passPhaseKnown;
};

