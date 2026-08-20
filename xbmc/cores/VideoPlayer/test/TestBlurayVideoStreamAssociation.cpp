/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */

#include "cores/VideoPlayer/DVDInputStreams/BlurayVideoStreamAssociation.h"
#include "cores/VideoPlayer/DVDStreamInfo.h"
#include "filesystem/bluray/MPLSParser.h"
#include "filesystem/bluray/PlaylistStructure.h"

#include <gtest/gtest.h>

namespace
{
XFILE::StreamInformation Stream(XFILE::BLURAY_STREAM_TYPE type, unsigned int pid)
{
  XFILE::StreamInformation stream;
  stream.type = type;
  stream.packetIdentifier = pid;
  return stream;
}

XFILE::SubPlayItemInformation SubPlayItem(unsigned int playItemId, unsigned int syncPts)
{
  XFILE::SubPlayItemInformation item;
  item.syncPlayItemId = playItemId;
  item.syncPts = syncPts;
  return item;
}

XFILE::BlurayPlaylistInformation VerifiedPlaylist(unsigned int playlistId = 800)
{
  using namespace XFILE;

  BlurayPlaylistInformation playlist;
  playlist.playlist = playlistId;
  playlist.playItems.resize(2);

  for (auto& playItem : playlist.playItems)
  {
    playItem.videoStreams.push_back(Stream(BLURAY_STREAM_TYPE::PLAYITEM, 0x1011));
    auto layer = Stream(BLURAY_STREAM_TYPE::SUBPATH_DOLBY_VISION_LAYER, 0x1015);
    layer.subpathId = 0;
    playItem.dolbyVisionStreams.push_back(std::move(layer));
  }

  SubPathInformation subpath;
  subpath.type = BLURAY_SUBPATH_TYPE::DOLBY_VISION_LAYER;
  subpath.subPlayItems.push_back(SubPlayItem(0, 90000));
  subpath.subPlayItems.push_back(SubPlayItem(1, 180000));
  playlist.subPaths.push_back(std::move(subpath));
  return playlist;
}
} // unnamed namespace

TEST(BlurayVideoStreamAssociationTest, OrdinaryVideoStreamHasNoDvAssociation)
{
  auto playlist = VerifiedPlaylist();
  playlist.playItems[0].dolbyVisionStreams.clear();

  EXPECT_FALSE(ResolveBlurayVideoStreamAssociation(playlist, 800, 0, 0x1011));
}

TEST(BlurayVideoStreamAssociationTest, VerifiedDolbyVisionLayerCarriesExactStaticFacts)
{
  const auto playlist = VerifiedPlaylist();

  const auto association = ResolveBlurayVideoStreamAssociation(playlist, 800, 0, 0x1015);
  ASSERT_TRUE(association);
  EXPECT_EQ(association->role, ContainerVideoContributorRole::ENHANCEMENT_LAYER);
  EXPECT_EQ(association->playlistId, 800U);
  EXPECT_EQ(association->playItemId, 0U);
  EXPECT_EQ(association->subpathId, 0U);
  EXPECT_EQ(association->streamPid, 0x1015U);
  EXPECT_EQ(association->relatedContributorStreamPid, 0x1011U);
  EXPECT_EQ(association->synchronizedPlayItemId, 0U);
  EXPECT_EQ(association->synchronizedPts, 90000U);
}

TEST(BlurayVideoStreamAssociationTest, VerifiedPrimaryCarriesRelatedEnhancementPid)
{
  const auto playlist = VerifiedPlaylist();

  const auto association = ResolveBlurayVideoStreamAssociation(playlist, 800, 1, 0x1011);
  ASSERT_TRUE(association);
  EXPECT_EQ(association->role, ContainerVideoContributorRole::PRIMARY);
  EXPECT_EQ(association->streamPid, 0x1011U);
  EXPECT_EQ(association->relatedContributorStreamPid, 0x1015U);
  EXPECT_EQ(association->synchronizedPlayItemId, 1U);
  EXPECT_EQ(association->synchronizedPts, 180000U);
}

TEST(BlurayVideoStreamAssociationTest, MagicPidWithoutVerifiedRelationshipIsNotTrusted)
{
  auto playlist = VerifiedPlaylist();
  playlist.subPaths[0].type = XFILE::BLURAY_SUBPATH_TYPE::OUTOFMUX_SYNCHRONOUS;

  EXPECT_FALSE(ResolveBlurayVideoStreamAssociation(playlist, 800, 0, 0x1015));
}

TEST(BlurayVideoStreamAssociationTest, OrdinarySecondaryVideoDoesNotBecomeEnhancementLayer)
{
  auto playlist = VerifiedPlaylist();
  playlist.playItems[0].secondaryVideoStreams.push_back(
      Stream(XFILE::BLURAY_STREAM_TYPE::PLAYITEM, 0x1015));
  playlist.playItems[0].dolbyVisionStreams.clear();

  EXPECT_FALSE(ResolveBlurayVideoStreamAssociation(playlist, 800, 0, 0x1015));
}

TEST(BlurayVideoStreamAssociationTest, PlayItemAndPlaylistTransitionsInvalidateOldFacts)
{
  const auto playlist = VerifiedPlaylist();

  ASSERT_TRUE(ResolveBlurayVideoStreamAssociation(playlist, 800, 0, 0x1015));
  EXPECT_FALSE(ResolveBlurayVideoStreamAssociation(playlist, 801, 0, 0x1015));

  auto nextPlayItem = playlist;
  nextPlayItem.subPaths[0].subPlayItems.erase(nextPlayItem.subPaths[0].subPlayItems.begin() + 1);
  EXPECT_FALSE(ResolveBlurayVideoStreamAssociation(nextPlayItem, 800, 1, 0x1015));
}

TEST(BlurayVideoStreamAssociationTest, StreamReopenAndSeekWithinDomainRebuildSameFacts)
{
  const auto playlist = VerifiedPlaylist();
  const auto first = ResolveBlurayVideoStreamAssociation(playlist, 800, 1, 0x1011);
  const auto reopened = ResolveBlurayVideoStreamAssociation(playlist, 800, 1, 0x1011);

  ASSERT_TRUE(first);
  ASSERT_TRUE(reopened);
  EXPECT_EQ(*first, *reopened);
}

TEST(BlurayVideoStreamAssociationTest, IncompleteOrAmbiguousTopologyFailsClosed)
{
  auto playlist = VerifiedPlaylist();
  playlist.playItems[0].videoStreams.push_back(Stream(XFILE::BLURAY_STREAM_TYPE::PLAYITEM, 0x1012));
  EXPECT_FALSE(ResolveBlurayVideoStreamAssociation(playlist, 800, 0, 0x1011));

  playlist = VerifiedPlaylist();
  playlist.subPaths[0].subPlayItems.push_back(SubPlayItem(0, 90000));
  EXPECT_FALSE(ResolveBlurayVideoStreamAssociation(playlist, 800, 0, 0x1015));
}

TEST(BlurayVideoStreamAssociationTest, DemuxAndStreamInfoPreserveOnlyExplicitAssociation)
{
  CDemuxStreamVideo ordinary;
  EXPECT_FALSE(ordinary.containerAssociation);

  CDemuxStreamVideo associated;
  const auto playlist = VerifiedPlaylist();
  associated.containerAssociation = ResolveBlurayVideoStreamAssociation(playlist, 800, 0, 0x1011);
  ASSERT_TRUE(associated.containerAssociation);

  CDVDStreamInfo copied{associated};
  EXPECT_EQ(copied.containerAssociation, associated.containerAssociation);

  CDVDStreamInfo assigned;
  assigned = copied;
  EXPECT_EQ(assigned.containerAssociation, associated.containerAssociation);
}
