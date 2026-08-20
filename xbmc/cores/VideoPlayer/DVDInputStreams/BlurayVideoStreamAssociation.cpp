/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "BlurayVideoStreamAssociation.h"

#include "filesystem/bluray/MPLSParser.h"
#include "filesystem/bluray/PlaylistStructure.h"

#include <algorithm>

namespace
{
using namespace XFILE;

bool IsPrimaryVideoStream(const StreamInformation& stream)
{
  return stream.type == BLURAY_STREAM_TYPE::PLAYITEM && stream.packetIdentifier != 0;
}

bool IsDolbyVisionLayerStream(const StreamInformation& stream)
{
  return stream.type == BLURAY_STREAM_TYPE::SUBPATH_DOLBY_VISION_LAYER &&
         stream.packetIdentifier != 0;
}

template<typename Range, typename Predicate>
const typename Range::value_type* FindOnly(const Range& range, Predicate predicate)
{
  const auto first = std::find_if(range.begin(), range.end(), predicate);
  if (first == range.end())
    return nullptr;

  return std::find_if(std::next(first), range.end(), predicate) == range.end() ? &*first : nullptr;
}
} // unnamed namespace

std::optional<ContainerVideoStreamAssociation>
ResolveBlurayVideoStreamAssociation(const XFILE::BlurayPlaylistInformation& playlist,
                                    uint32_t activePlaylistId,
                                    uint32_t activePlayItemId,
                                    uint32_t streamPid)
{
  // The active libbluray playlist and the independently parsed MPLS must name
  // the same immutable source domain. Any disagreement fails closed.
  if (playlist.playlist != activePlaylistId || activePlayItemId >= playlist.playItems.size() ||
      streamPid == 0)
    return std::nullopt;

  const auto& playItem = playlist.playItems[activePlayItemId];
  const StreamInformation* const primary =
      FindOnly(playItem.videoStreams, IsPrimaryVideoStream);
  const StreamInformation* const layer =
      FindOnly(playItem.dolbyVisionStreams, IsDolbyVisionLayerStream);

  // A DV layer declaration is meaningful only when its subpath is present,
  // explicitly typed as Dolby Vision, and has one subplay-item synchronized
  // to this active main play-item. No PID convention is accepted as proof.
  if (!primary || !layer || layer->subpathId >= playlist.subPaths.size())
    return std::nullopt;

  const auto& subpath = playlist.subPaths[layer->subpathId];
  if (subpath.type != BLURAY_SUBPATH_TYPE::DOLBY_VISION_LAYER)
    return std::nullopt;

  const auto synchronized = FindOnly(
      subpath.subPlayItems,
      [activePlayItemId](const SubPlayItemInformation& item)
      { return item.syncPlayItemId == activePlayItemId; });
  if (!synchronized)
    return std::nullopt;

  ContainerVideoStreamAssociation association;
  association.playlistId = activePlaylistId;
  association.playItemId = activePlayItemId;
  association.subpathId = layer->subpathId;
  association.synchronizedPlayItemId = synchronized->syncPlayItemId;
  association.synchronizedPts = synchronized->syncPts;

  if (streamPid == primary->packetIdentifier)
  {
    association.role = ContainerVideoContributorRole::PRIMARY;
    association.streamPid = primary->packetIdentifier;
    association.relatedContributorStreamPid = layer->packetIdentifier;
  }
  else if (streamPid == layer->packetIdentifier)
  {
    association.role = ContainerVideoContributorRole::ENHANCEMENT_LAYER;
    association.streamPid = layer->packetIdentifier;
    association.relatedContributorStreamPid = primary->packetIdentifier;
  }
  else
  {
    return std::nullopt;
  }

  return association.IsStructurallyValid() ? std::optional{association} : std::nullopt;
}
