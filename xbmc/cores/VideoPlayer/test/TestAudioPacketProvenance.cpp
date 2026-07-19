/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDCodecs/Audio/AudioPacketProvenance.h"

#include <gtest/gtest.h>

TEST(TestAudioPacketProvenance, ValidPayload)
{
  const AudioPacketIdentity identity{7, 11};

  EXPECT_EQ(GetAudioPacketProvenanceResult(true, &identity, sizeof(identity)),
            AudioPacketProvenanceResult::VALID);
}

TEST(TestAudioPacketProvenance, MissingPayload)
{
  EXPECT_EQ(GetAudioPacketProvenanceResult(false, nullptr, 0),
            AudioPacketProvenanceResult::MISSING);
}

TEST(TestAudioPacketProvenance, WrongSizedPayload)
{
  const AudioPacketIdentity identity{7, 11};

  EXPECT_EQ(GetAudioPacketProvenanceResult(true, &identity, sizeof(identity) - 1),
            AudioPacketProvenanceResult::MALFORMED);
}

TEST(TestAudioPacketProvenance, NullPayloadPointerIsMalformed)
{
  EXPECT_EQ(GetAudioPacketProvenanceResult(true, nullptr, sizeof(AudioPacketIdentity)),
            AudioPacketProvenanceResult::MALFORMED);
}

TEST(TestAudioPacketProvenance, ZeroIdentityIsInvalid)
{
  const AudioPacketIdentity identity{};

  EXPECT_EQ(GetAudioPacketProvenanceResult(true, &identity, sizeof(identity)),
            AudioPacketProvenanceResult::INVALID_IDENTITY);
}

TEST(TestAudioPacketProvenance, ValidIdentity)
{
  const AudioPacketIdentity identity{1, 1};

  EXPECT_TRUE(identity.IsValid());
  EXPECT_EQ(GetAudioPacketProvenanceResult(true, &identity, sizeof(identity)),
            AudioPacketProvenanceResult::VALID);
}
