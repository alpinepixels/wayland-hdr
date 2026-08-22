/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboFELCapability.h"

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
