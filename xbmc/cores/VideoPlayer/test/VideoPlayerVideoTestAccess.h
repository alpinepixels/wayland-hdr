/*
 * Copyright (C) 2026 Team Kodi
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/VideoPlayerVideo.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"

class CTestVideoPlayerVideoAccess
{
public:
  static void CompleteRetainedFirstPicture(CVideoPlayerVideo& video, double startupTimestamp)
  {
    video.m_syncState = IDVDStreamPlayer::SYNC_STARTING;
    video.m_outputSate = CVideoPlayerVideo::OUTPUT_NORMAL;
    video.m_pendingVideoStartTimestamp = startupTimestamp;
    video.CompletePictureOutput();
  }

  // Join an accepted RenderManager producer admission to the actual startup-completion method.
  // The Vulkan fixture exercises the renderer path separately because it has no decoder thread
  // or configured render-thread loop in which to call OutputPicture().
  static bool CompleteAcceptedRendererSubmission(
      CVideoPlayerVideo& video,
      const VideoPicture& picture,
      const CRenderManager::PictureSubmissionOutcome& submission,
      double startupTimestamp)
  {
    if (!submission.Accepted())
      return false;

    video.m_picture.CopyRef(picture);
    video.m_syncState = IDVDStreamPlayer::SYNC_STARTING;
    video.m_outputSate = CVideoPlayerVideo::OUTPUT_NORMAL;
    video.m_pendingVideoStartTimestamp = startupTimestamp;
    video.CompletePictureOutput();
    return true;
  }

  static bool HasPendingStartupTimestamp(const CVideoPlayerVideo& video)
  {
    return video.m_pendingVideoStartTimestamp.has_value();
  }
};
