/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - see LICENSES/README.md
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoLifecycleTransitionReason.h"

#include <gtest/gtest.h>

using KODI::VIDEO::VideoLifecycleTransitionReason;
using KODI::VIDEO::VideoLifecycleTransitionReasonName;

TEST(TestVideoLifecycleTransitionReason, DiagnosticNamesAreStable)
{
  EXPECT_STREQ(VideoLifecycleTransitionReasonName(VideoLifecycleTransitionReason::OPEN), "OPEN");
  EXPECT_STREQ(VideoLifecycleTransitionReasonName(VideoLifecycleTransitionReason::FLUSH), "FLUSH");
  EXPECT_STREQ(VideoLifecycleTransitionReasonName(VideoLifecycleTransitionReason::SEEK), "SEEK");
  EXPECT_STREQ(VideoLifecycleTransitionReasonName(VideoLifecycleTransitionReason::DECODER_RESET),
               "DECODER_RESET");
  EXPECT_STREQ(VideoLifecycleTransitionReasonName(VideoLifecycleTransitionReason::FORMAT_CHANGE),
               "FORMAT_CHANGE");
  EXPECT_STREQ(VideoLifecycleTransitionReasonName(
                   VideoLifecycleTransitionReason::STREAM_RECONFIGURE),
               "STREAM_RECONFIGURE");
  EXPECT_STREQ(VideoLifecycleTransitionReasonName(
                   VideoLifecycleTransitionReason::OUTPUT_RECONFIGURE),
               "OUTPUT_RECONFIGURE");
  EXPECT_STREQ(VideoLifecycleTransitionReasonName(VideoLifecycleTransitionReason::SHUTDOWN),
               "SHUTDOWN");
  EXPECT_STREQ(VideoLifecycleTransitionReasonName(VideoLifecycleTransitionReason::UNKNOWN),
               "UNKNOWN");
}
