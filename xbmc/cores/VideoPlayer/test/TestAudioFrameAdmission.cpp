/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDCodecs/Audio/AudioFrameAdmission.h"

#include <gtest/gtest.h>

#include <type_traits>

TEST(TestAudioFrameAdmission, ValidIdentityOnActiveTimelineIsAdmitted)
{
  EXPECT_EQ(GetAudioFrameAdmissionResult({11, 13}, 13), AudioFrameAdmissionResult::ADMITTED);
}

TEST(TestAudioFrameAdmission, ZeroIdentityIsInvalid)
{
  EXPECT_EQ(GetAudioFrameAdmissionResult({}, 13),
            AudioFrameAdmissionResult::INVALID_IDENTITY);
}

TEST(TestAudioFrameAdmission, MissingPacketSequenceIsInvalid)
{
  EXPECT_EQ(GetAudioFrameAdmissionResult({0, 13}, 13),
            AudioFrameAdmissionResult::INVALID_IDENTITY);
}

TEST(TestAudioFrameAdmission, MissingTimelineGenerationIsInvalid)
{
  EXPECT_EQ(GetAudioFrameAdmissionResult({11, 0}, 13),
            AudioFrameAdmissionResult::INVALID_IDENTITY);
}

TEST(TestAudioFrameAdmission, OlderTimelineIsStale)
{
  EXPECT_EQ(GetAudioFrameAdmissionResult({11, 12}, 13),
            AudioFrameAdmissionResult::STALE_TIMELINE);
}

TEST(TestAudioFrameAdmission, NewerTimelineIsStale)
{
  EXPECT_EQ(GetAudioFrameAdmissionResult({11, 14}, 13),
            AudioFrameAdmissionResult::STALE_TIMELINE);
}

TEST(TestAudioFrameAdmission, InvalidIdentityIsNotClassifiedAsStale)
{
  EXPECT_EQ(GetAudioFrameAdmissionResult({0, 12}, 13),
            AudioFrameAdmissionResult::INVALID_IDENTITY);
}

TEST(TestAudioFrameAdmission, PtsIsNotPartOfAdmission)
{
  using AdmissionHelper = decltype(&GetAudioFrameAdmissionResult);

  static_assert(std::is_invocable_r_v<AudioFrameAdmissionResult, AdmissionHelper,
                                      const AudioPacketIdentity&, uint64_t>);
  static_assert(!std::is_invocable_v<AdmissionHelper, const AudioPacketIdentity&, uint64_t,
                                     double>);

  EXPECT_EQ(GetAudioFrameAdmissionResult({11, 13}, 13), AudioFrameAdmissionResult::ADMITTED);
}
