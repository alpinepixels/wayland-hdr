/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "guilib/guiinfo/VideoGUIInfoPresentation.h"

#include <gtest/gtest.h>

#include <utility>

using namespace KODI::GUILIB::GUIINFO;
using namespace KODI::VIDEO;

namespace
{
VideoSourceCodedFact Known(std::string value)
{
  return {std::move(value), VideoSourceFactAvailability::KNOWN, VideoSourceFactOrigin::STREAM};
}

VideoSourceCodedFact NotKnown(VideoSourceFactAvailability availability)
{
  return {{}, availability, VideoSourceFactOrigin::UNRESOLVED};
}
} // unnamed namespace

TEST(TestVideoGUIInfoPresentation, IndividualKnownFactsPreserveCanonicalValues)
{
  EXPECT_EQ(GetPresentationCodedFactValue(Known("hevc")), "hevc");
  EXPECT_EQ(GetPresentationCodedFactValue(Known("main-10")), "main-10");
  EXPECT_EQ(GetPresentationCodedFactValue(Known("5.1")), "5.1");
  EXPECT_EQ(GetPresentationCodedFactValue(Known("matroska-webm")), "matroska-webm");
}

TEST(TestVideoGUIInfoPresentation, NonKnownFactsAreEmpty)
{
  for (const auto availability : {VideoSourceFactAvailability::KNOWN_ABSENT,
                                  VideoSourceFactAvailability::NOT_OBSERVED,
                                  VideoSourceFactAvailability::UNRESOLVED})
  {
    EXPECT_TRUE(GetPresentationCodedFactValue(NotKnown(availability)).empty());
  }
}

TEST(TestVideoGUIInfoPresentation, FriendlySummaryUsesQualifiedPrecision)
{
  VideoSourceCodedFormat coded;
  coded.codec = Known("hevc");
  coded.profile = Known("main-10");
  coded.level = Known("5.1");
  coded.container = Known("matroska-webm");

  EXPECT_EQ(FormatPresentationCodedSource(coded), "HEVC Main 10 • MKV/WebM");
}

TEST(TestVideoGUIInfoPresentation, FriendlyMappingsRemainCanonical)
{
  VideoSourceCodedFormat coded;
  coded.codec = Known("h264");
  coded.profile = Known("high");
  coded.container = Known("iso-base-media");

  EXPECT_EQ(FormatPresentationCodedSource(coded), "H.264 High • MP4/MOV");
}

TEST(TestVideoGUIInfoPresentation, UnknownProfileDoesNotSuppressKnownSummaryFacts)
{
  VideoSourceCodedFormat coded;
  coded.codec = Known("hevc");
  coded.container = Known("matroska-webm");

  EXPECT_EQ(FormatPresentationCodedSource(coded), "HEVC • MKV/WebM");
}

TEST(TestVideoGUIInfoPresentation, UnknownContainerDoesNotSuppressCodecProfile)
{
  VideoSourceCodedFormat coded;
  coded.codec = Known("hevc");
  coded.profile = Known("main-10");

  EXPECT_EQ(FormatPresentationCodedSource(coded), "HEVC Main 10");
}

TEST(TestVideoGUIInfoPresentation, NoKnownFactsProduceEmptySummary)
{
  VideoSourceCodedFormat coded;
  EXPECT_TRUE(FormatPresentationCodedSource(coded).empty());
}

TEST(TestVideoGUIInfoPresentation, ContainerFamilyDoesNotUseFilenamePrecision)
{
  VideoSourceCodedFormat coded;
  coded.container = Known("matroska-webm");

  EXPECT_EQ(FormatPresentationCodedSource(coded), "MKV/WebM");
}
