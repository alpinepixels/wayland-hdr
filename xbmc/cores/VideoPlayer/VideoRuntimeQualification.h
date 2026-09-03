/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VideoPresentationInfo.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace KODI::VIDEO
{

enum class VideoRuntimeQualificationStage
{
  UNOBSERVED,
  DECODER_CAPABLE,
  DECODED,
  IMPORTABLE,
  RENDER_QUALIFIED,
  RUNTIME_QUALIFIED,
  OUTPUT_CHARACTERIZED,
};

enum class VideoRuntimeQualificationOutcome
{
  PASS,
  FAIL,
  PARTIAL,
  NOT_APPLICABLE,
  UNOBSERVED,
};

struct VideoRuntimeQualificationEvidence
{
  std::string sessionId{"unknown"};
  std::string sampleId{"unknown"};
  std::string codec{"unknown"};
  std::string decoderRoute{"unknown"};
  bool decoderCapable{false};
  bool renderQualified{false};
  bool runtimeQualified{false};
  bool outputCharacterized{false};
  bool lifecycleQualified{false};
  VideoRuntimeQualificationOutcome outcome{VideoRuntimeQualificationOutcome::UNOBSERVED};
  std::string event{"observation"};
  std::string failure;

  // These are copied from the FS6 authority by the caller. Empty means the
  // authority did not publish that fact; the probe never invents one.
  std::string processingTarget{"UNKNOWN"};
  std::string eglChannelDepth{"UNKNOWN"};
  std::string eglSurfaceGeneration{"UNKNOWN"};
  std::string waylandCommitted{"UNKNOWN"};
  std::string waylandGeneration{"UNKNOWN"};

  // Renderer-owned Dolby execution evidence. These are observations only;
  // currentness remains established by VideoPresentationInfo and the
  // RenderManager realization seam.
  std::string dolbyDescription{"UNKNOWN"};
  std::string dolbyBaseResource{"UNKNOWN"};
  std::string dolbyEnhancementResource{"UNKNOWN"};
  std::string dolbyNlq{"UNKNOWN"};
  std::string dolbyEnhancementContributor{"UNKNOWN"};
  std::string dolbyEnhancementImported{"UNKNOWN"};
};

struct VideoRuntimeQualificationRecord
{
  VideoRuntimeQualificationStage stage{VideoRuntimeQualificationStage::UNOBSERVED};
  VideoRuntimeQualificationOutcome outcome{VideoRuntimeQualificationOutcome::UNOBSERVED};
  VideoPresentationInfo presentation;
  VideoRuntimeQualificationEvidence evidence;

  [[nodiscard]] std::string Serialize() const;
};

class VideoRuntimeQualificationProbe
{
public:
  [[nodiscard]] std::optional<VideoRuntimeQualificationRecord> Observe(
      const VideoPresentationInfo& presentation,
      const VideoRuntimeQualificationEvidence& evidence);

  [[nodiscard]] const std::vector<VideoRuntimeQualificationRecord>& Records() const
  {
    return m_records;
  }

  void Reset() { m_records.clear(); }

private:
  std::vector<VideoRuntimeQualificationRecord> m_records;
};

[[nodiscard]] const char* ToString(VideoRuntimeQualificationStage stage) noexcept;
[[nodiscard]] const char* ToString(VideoRuntimeQualificationOutcome outcome) noexcept;

} // namespace KODI::VIDEO
