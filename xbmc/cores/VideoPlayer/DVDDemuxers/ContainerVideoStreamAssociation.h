/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstdint>

/*! \brief Immutable, container-defined role of one video elementary stream.
 *
 * This identifies a stream's relationship within one active container
 * play-item domain. It deliberately contains no packet timestamp, decoder
 * sequence, VideoPictureIdentity, renderer resource, or GPU identity.
 */
enum class ContainerVideoContributorRole : uint8_t
{
  PRIMARY,
  ENHANCEMENT_LAYER,
};

/*! \brief Immutable source/container facts for one video contributor.
 *
 * The synchronizedPlayItemId and synchronizedPts are copied verbatim from
 * Blu-ray MPLS subplay-item topology. They describe static container
 * synchronization, not a proof that any two decoded access units match.
 */
struct ContainerVideoStreamAssociation
{
  ContainerVideoContributorRole role{ContainerVideoContributorRole::PRIMARY};
  uint32_t playlistId{};
  uint32_t playItemId{};
  uint32_t subpathId{};
  uint32_t streamPid{};
  uint32_t relatedContributorStreamPid{};
  uint32_t synchronizedPlayItemId{};
  uint32_t synchronizedPts{};

  [[nodiscard]] bool IsStructurallyValid() const
  {
    // Blu-ray play-item and subpath identifiers are zero-based; PID zero is
    // the only invalid elementary-stream identifier in this representation.
    return streamPid != 0 && relatedContributorStreamPid != 0;
  }

  [[nodiscard]] bool operator==(const ContainerVideoStreamAssociation&) const = default;
};
