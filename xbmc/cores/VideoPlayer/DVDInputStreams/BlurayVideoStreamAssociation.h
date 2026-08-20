/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "DVDDemuxers/ContainerVideoStreamAssociation.h"

#include <cstdint>
#include <optional>

namespace XFILE
{
struct BlurayPlaylistInformation;
}

/*! \brief Resolve only source-proven Blu-ray video contributor facts.
 *
 * This resolver is intentionally a static stream-topology boundary. It does
 * not inspect packets and cannot authorize decoded-picture or FEL pairing.
 */
[[nodiscard]] std::optional<ContainerVideoStreamAssociation>
ResolveBlurayVideoStreamAssociation(const XFILE::BlurayPlaylistInformation& playlist,
                                    uint32_t activePlaylistId,
                                    uint32_t activePlayItemId,
                                    uint32_t streamPid);
