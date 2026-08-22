/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboFELCapability.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboHdr10PlusCapability.h"

#include <libplacebo/config.h>

#include <gtest/gtest.h>

using namespace KODI::VIDEO::LIBPLACEBO;

TEST(LibplaceboFELCapabilityTest, CapabilityAdvertisesResidualOnlyWithCompleteUpstreamApi)
{
#if PL_API_VER >= 367 && defined(PL_HAVE_DOVI)
  EXPECT_TRUE(LIBPLACEBO_HAS_DOVI_FEL_API);
  EXPECT_EQ(LibplaceboDolbyVisionCapability(),
            KODI::VIDEO::DolbyVisionProcessingCapability::RESIDUAL_FEL);
#elif defined(PL_HAVE_DOVI)
  EXPECT_FALSE(LIBPLACEBO_HAS_DOVI_FEL_API);
  EXPECT_EQ(LibplaceboDolbyVisionCapability(),
            KODI::VIDEO::DolbyVisionProcessingCapability::RESHAPE_ONLY);
#else
  EXPECT_FALSE(LIBPLACEBO_HAS_DOVI_FEL_API);
  EXPECT_EQ(LibplaceboDolbyVisionCapability(),
            KODI::VIDEO::DolbyVisionProcessingCapability::NONE);
#endif
}

TEST(LibplaceboHdr10PlusCapabilityTest, CapabilityComesFromTheLibavMappingHeader)
{
#ifdef PL_HAVE_LAV_HDR
  EXPECT_TRUE(LIBPLACEBO_HAS_LIBAV_HDR_API);
  EXPECT_EQ(LibplaceboHdr10PlusCapability(), KODI::VIDEO::Hdr10PlusCapability::PROCESS);
#else
  EXPECT_FALSE(LIBPLACEBO_HAS_LIBAV_HDR_API);
  EXPECT_EQ(LibplaceboHdr10PlusCapability(), KODI::VIDEO::Hdr10PlusCapability::NONE);
#endif
}
