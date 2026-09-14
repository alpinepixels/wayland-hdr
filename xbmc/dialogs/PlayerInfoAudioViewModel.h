/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "dialogs/PlayerInfoAudioSnapshot.h"

#include <string>
#include <vector>

enum class PlayerInfoAudioSection
{
  SOURCE,
  OUTPUT,
};

enum class PlayerInfoAudioField
{
  FORMAT,
  PROFILE,
  CHANNELS,
  CHANNEL_LAYOUT,
  SAMPLE_RATE,
  BIT_DEPTH,
  BITRATE,
  ROUTE,
  ENCODED_FORMAT,
  SINK_DATA_FORMAT,
  SINK_SAMPLE_RATE,
  SINK_CHANNELS,
  SINK_CHANNEL_LAYOUT,
  BACKEND,
  DEVICE,
};

struct PlayerInfoAudioRow
{
  PlayerInfoAudioField field;
  std::string value;
};

struct PlayerInfoAudioSectionModel
{
  PlayerInfoAudioSection section;
  std::vector<PlayerInfoAudioRow> rows;
};

struct PlayerInfoAudioViewModel
{
  std::vector<PlayerInfoAudioRow> normalSource;
  std::vector<PlayerInfoAudioRow> normalOutput;
  std::vector<PlayerInfoAudioSectionModel> technical;
};

[[nodiscard]] PlayerInfoAudioViewModel BuildPlayerInfoAudioViewModel(
    const PlayerInfoAudioSnapshot& snapshot);
