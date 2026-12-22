/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "dialogs/PlayerInfoVideoSnapshot.h"

#include <string>
#include <vector>

enum class PlayerInfoVideoSection
{
  SOURCE,
  HDR,
  STATIC_HDR_METADATA,
  DECODE,
  VIDEO_PROCESSING,
  PRESENTATION,
  DISPLAY,
  PLAYBACK,
};

enum class PlayerInfoVideoField
{
  FORMAT,
  CODEC,
  PICTURE,
  COLOUR,
  BIT_DEPTH,
  STRUCTURE,
  METADATA,
  DECODE,
  VIDEO_PIPELINE,
  CONTAINER,
  PROFILE,
  LEVEL,
  CODED_SIZE,
  DISPLAY_SIZE,
  FRAME_RATE,
  SCAN,
  ASPECT_RATIO,
  PIXEL_FORMAT,
  CHROMA_SUBSAMPLING,
  CHROMA_LOCATION,
  PRIMARIES,
  TRANSFER,
  MATRIX,
  RANGE,
  HDR_PROFILE,
  HDR_LEVEL,
  DV_VERSION,
  BASE_LAYER,
  ENHANCEMENT_LAYER,
  RPU,
  BL_COMPATIBILITY_ID,
  MASTERING_DISPLAY,
  MASTERING_MAXIMUM,
  MASTERING_MINIMUM,
  MAX_CLL,
  MAX_FALL,
  WHITE_POINT,
  DECODED_FORMAT,
  DECODED_SIZE,
  SURFACE_DEPTH,
  IMPORT,
  RENDERER,
  PROCESSING,
  RENDER_TARGET,
  TONE_MAPPING,
  SCALING,
  PEAK_DETECTION,
  TARGET_TRANSFER,
  TARGET_PRIMARIES,
  VIDEO_OUTPUT,
  FEL_VERIFICATION,
  RPU_PROCESSING,
  NATIVE_OUTPUT_STORAGE,
  RENDER_DEVICE,
  TONE_MAPPING_ROUTE,
};

enum class PlayerInfoVideoValueState
{
  VALUE,
  PRESENT,
  ACTIVE,
  DISABLED,
  NOT_REQUIRED,
  UNVERIFIED,
  SYSTEM_MANAGED,
};

struct PlayerInfoVideoRow
{
  PlayerInfoVideoField field;
  PlayerInfoVideoValueState state{PlayerInfoVideoValueState::VALUE};
  std::string value;
};

struct PlayerInfoVideoSectionModel
{
  PlayerInfoVideoSection section;
  std::vector<PlayerInfoVideoRow> rows;
};

struct PlayerInfoVideoViewModel
{
  std::vector<PlayerInfoVideoRow> normalSource;
  std::vector<PlayerInfoVideoRow> normalOutput;
  std::vector<PlayerInfoVideoSectionModel> technical;
};

[[nodiscard]] PlayerInfoVideoViewModel BuildPlayerInfoVideoViewModel(
    const PlayerInfoVideoSnapshot& snapshot);
