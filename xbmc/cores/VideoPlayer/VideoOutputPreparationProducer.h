/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "VideoOutputPreparationCollector.h"

#include <cmath>
#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>

namespace KODI::VIDEO
{

enum class OutputPreparationProducerPublicationStatus
{
  PUBLISHED,
  UNCHANGED,
  INVALID,
  GENERATION_EXHAUSTED,
  STALE_SNAPSHOT,
};

enum class OutputPreparationProducerPublicationMode
{
  SEMANTIC_UPDATE,
  NEW_PHYSICAL_LIFETIME,
};

struct OutputPreparationProducerPublicationResult
{
  OutputPreparationProducerPublicationStatus status{
      OutputPreparationProducerPublicationStatus::INVALID};
  uint64_t publicationGeneration{0};
};

[[nodiscard]] constexpr bool IsValidOutputPreparationAvailability(
    OutputPreparationAvailability value)
{
  switch (value)
  {
    case OutputPreparationAvailability::AVAILABLE:
    case OutputPreparationAvailability::INCOMPLETE:
    case OutputPreparationAvailability::UNSUPPORTED:
      return true;
  }
  return false;
}

[[nodiscard]] constexpr bool IsValidOutputPreparationSupport(OutputPreparationSupport value)
{
  switch (value)
  {
    case OutputPreparationSupport::UNSUPPORTED:
    case OutputPreparationSupport::SUPPORTED:
      return true;
  }
  return false;
}

[[nodiscard]] constexpr bool IsValidOutputSurfaceEncoding(OutputSurfaceEncoding value)
{
  switch (value)
  {
    case OutputSurfaceEncoding::SDR:
    case OutputSurfaceEncoding::PQ:
    case OutputSurfaceEncoding::HLG:
      return true;
  }
  return false;
}

[[nodiscard]] constexpr bool IsValidVideoRenderTargetFormat(VideoRenderTargetFormat value)
{
  switch (value)
  {
    case VideoRenderTargetFormat::RGBA8:
    case VideoRenderTargetFormat::RGBA16_FLOAT:
    case VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER:
      return true;
  }
  return false;
}

[[nodiscard]] constexpr bool IsValidGuiCompositeEncoding(GuiCompositeEncoding value)
{
  switch (value)
  {
    case GuiCompositeEncoding::SDR_DIRECT:
    case GuiCompositeEncoding::SDR_IN_PQ:
    case GuiCompositeEncoding::SDR_IN_HLG:
      return true;
  }
  return false;
}

[[nodiscard]] constexpr bool IsValidProducerOutputEncoding(OutputEncoding value)
{
  switch (value)
  {
    case OutputEncoding::SDR_BT709:
    case OutputEncoding::PQ_BT2020:
    case OutputEncoding::HLG_BT2020:
    case OutputEncoding::NATIVE_DOLBY_VISION:
      return true;
    case OutputEncoding::INVALID:
      return false;
  }
  return false;
}

struct OutputSurfacePreparationProducerFacts
{
  OutputPreparationAvailability availability{OutputPreparationAvailability::INCOMPLETE};
  OutputSurfaceEncoding encoding{OutputSurfaceEncoding::SDR};
  uint8_t channelDepth{0};
  std::optional<OutputColorRange> range;
  OutputPreparationSupport nativeHlg{OutputPreparationSupport::UNSUPPORTED};

  [[nodiscard]] bool IsValid() const
  {
    if (!IsValidOutputPreparationAvailability(availability) ||
        !IsValidOutputSurfaceEncoding(encoding) ||
        !IsValidOutputPreparationSupport(nativeHlg))
    {
      return false;
    }

    return availability != OutputPreparationAvailability::AVAILABLE ||
           (channelDepth != 0 && range.has_value());
  }

  [[nodiscard]] bool operator==(const OutputSurfacePreparationProducerFacts& other) const
  {
    return availability == other.availability && encoding == other.encoding &&
           channelDepth == other.channelDepth && range == other.range &&
           nativeHlg == other.nativeHlg;
  }
};

struct VideoRenderTargetPreparationProducerFacts
{
  OutputPreparationAvailability availability{OutputPreparationAvailability::INCOMPLETE};
  uint64_t executionContextGeneration{0};
  OutputEncoding encoding{OutputEncoding::INVALID};
  std::optional<OutputColorRange> range;
  uint32_t allocationWidth{0};
  uint32_t allocationHeight{0};
  VideoRenderTargetFormat format{VideoRenderTargetFormat::RGBA16_FLOAT};
  OutputPreparationSupport nativeHlg{OutputPreparationSupport::UNSUPPORTED};

  [[nodiscard]] bool IsValid() const
  {
    if (!IsValidOutputPreparationAvailability(availability) ||
        !IsValidVideoRenderTargetFormat(format) ||
        !IsValidOutputPreparationSupport(nativeHlg))
    {
      return false;
    }

    return availability != OutputPreparationAvailability::AVAILABLE ||
           (executionContextGeneration != 0 && IsValidProducerOutputEncoding(encoding) &&
            range.has_value() && allocationWidth != 0 && allocationHeight != 0);
  }

  [[nodiscard]] bool operator==(const VideoRenderTargetPreparationProducerFacts& other) const
  {
    return availability == other.availability &&
           executionContextGeneration == other.executionContextGeneration &&
           encoding == other.encoding && range == other.range &&
           allocationWidth == other.allocationWidth &&
           allocationHeight == other.allocationHeight && format == other.format &&
           nativeHlg == other.nativeHlg;
  }
};

struct GuiCompositePreparationProducerFacts
{
  OutputPreparationAvailability availability{OutputPreparationAvailability::INCOMPLETE};
  GuiCompositeEncoding encoding{GuiCompositeEncoding::SDR_DIRECT};
  float sdrReferenceWhiteNits{0.0F};
  std::optional<OutputColorRange> range;
  OutputPreparationSupport nativeHlg{OutputPreparationSupport::UNSUPPORTED};
  // Exact backend GUI resource identity when this producer has a genuine
  // modern resource. Zero remains the explicit legacy compatibility path.
  uint64_t preparedResourceGeneration{0};

  [[nodiscard]] bool IsValid() const
  {
    if (!IsValidOutputPreparationAvailability(availability) ||
        !IsValidGuiCompositeEncoding(encoding) ||
        !IsValidOutputPreparationSupport(nativeHlg) ||
        !std::isfinite(sdrReferenceWhiteNits))
    {
      return false;
    }

    return availability != OutputPreparationAvailability::AVAILABLE ||
           (sdrReferenceWhiteNits > 0.0F && range.has_value());
  }

  [[nodiscard]] bool operator==(const GuiCompositePreparationProducerFacts& other) const
  {
    return availability == other.availability && encoding == other.encoding &&
         sdrReferenceWhiteNits == other.sdrReferenceWhiteNits && range == other.range &&
           nativeHlg == other.nativeHlg &&
           preparedResourceGeneration == other.preparedResourceGeneration;
  }
};

template<typename Facts>
struct OutputPreparationProducerSnapshot
{
  uint64_t publicationGeneration{0};
  Facts facts;

  [[nodiscard]] bool IsValid() const
  {
    return publicationGeneration != 0 && facts.IsValid();
  }
};

using OutputSurfacePreparationProducerSnapshot =
    OutputPreparationProducerSnapshot<OutputSurfacePreparationProducerFacts>;
using VideoRenderTargetPreparationProducerSnapshot =
    OutputPreparationProducerSnapshot<VideoRenderTargetPreparationProducerFacts>;
using GuiCompositePreparationProducerSnapshot =
    OutputPreparationProducerSnapshot<GuiCompositePreparationProducerFacts>;

template<typename Facts>
class OutputPreparationProducerState
{
public:
  using Snapshot = OutputPreparationProducerSnapshot<Facts>;

  [[nodiscard]] OutputPreparationProducerPublicationResult Publish(
      const Facts& facts,
      OutputPreparationProducerPublicationMode mode =
          OutputPreparationProducerPublicationMode::SEMANTIC_UPDATE)
  {
    std::scoped_lock lock(m_mutex);

    return PublishLocked(facts, mode);
  }

  [[nodiscard]] OutputPreparationProducerPublicationResult PublishIfCurrent(
      const Snapshot& expected,
      const Facts& facts,
      OutputPreparationProducerPublicationMode mode =
          OutputPreparationProducerPublicationMode::SEMANTIC_UPDATE)
  {
    std::scoped_lock lock(m_mutex);
    if (m_snapshot.publicationGeneration != expected.publicationGeneration ||
        !(m_snapshot.facts == expected.facts))
    {
      return {OutputPreparationProducerPublicationStatus::STALE_SNAPSHOT,
              m_snapshot.publicationGeneration};
    }

    return PublishLocked(facts, mode);
  }

  [[nodiscard]] Snapshot GetSnapshot() const
  {
    std::scoped_lock lock(m_mutex);
    return m_snapshot;
  }

  // Deterministic generation-exhaustion coverage only.
  void SetPublicationGenerationForTest(uint64_t generation)
  {
    std::scoped_lock lock(m_mutex);
    m_lastPublicationGeneration = generation;
    if (m_snapshot.publicationGeneration != 0)
      m_snapshot.publicationGeneration = generation;
  }

private:
  [[nodiscard]] OutputPreparationProducerPublicationResult PublishLocked(
      const Facts& facts, OutputPreparationProducerPublicationMode mode)
  {

    if (!facts.IsValid())
    {
      return {OutputPreparationProducerPublicationStatus::INVALID, m_lastPublicationGeneration};
    }

    if (m_snapshot.publicationGeneration != 0 && m_snapshot.facts == facts &&
        mode == OutputPreparationProducerPublicationMode::SEMANTIC_UPDATE)
    {
      return {OutputPreparationProducerPublicationStatus::UNCHANGED,
              m_snapshot.publicationGeneration};
    }

    if (m_lastPublicationGeneration == std::numeric_limits<uint64_t>::max())
    {
      return {OutputPreparationProducerPublicationStatus::GENERATION_EXHAUSTED,
              m_lastPublicationGeneration};
    }

    Snapshot candidate;
    candidate.publicationGeneration = m_lastPublicationGeneration + 1;
    candidate.facts = facts;
    m_snapshot = candidate;
    m_lastPublicationGeneration = candidate.publicationGeneration;
    return {OutputPreparationProducerPublicationStatus::PUBLISHED,
            candidate.publicationGeneration};
  }
  mutable std::mutex m_mutex;
  Snapshot m_snapshot;
  uint64_t m_lastPublicationGeneration{0};
};


class VideoRenderTargetPreparationProducerOwner
{
public:
  [[nodiscard]] OutputPreparationProducerPublicationResult BeginPhysicalLifetime(
      uint64_t executionContextGeneration,
      OutputEncoding encoding,
      VideoRenderTargetFormat format = VideoRenderTargetFormat::RGBA16_FLOAT,
      OutputPreparationSupport nativeHlg = OutputPreparationSupport::UNSUPPORTED)
  {
    VideoRenderTargetPreparationProducerFacts facts;
    facts.availability = OutputPreparationAvailability::INCOMPLETE;
    facts.executionContextGeneration = executionContextGeneration;
    facts.encoding = encoding;
    facts.format = format;
    facts.nativeHlg = nativeHlg;
    return m_state.Publish(
        facts, OutputPreparationProducerPublicationMode::NEW_PHYSICAL_LIFETIME);
  }

  [[nodiscard]] OutputPreparationProducerPublicationResult PublishAvailable(
      uint64_t executionContextGeneration,
      OutputEncoding encoding,
      OutputColorRange range,
      uint32_t allocationWidth,
      uint32_t allocationHeight,
      VideoRenderTargetFormat format = VideoRenderTargetFormat::RGBA16_FLOAT,
      OutputPreparationSupport nativeHlg = OutputPreparationSupport::UNSUPPORTED)
  {
    VideoRenderTargetPreparationProducerFacts facts;
    facts.availability = OutputPreparationAvailability::AVAILABLE;
    facts.executionContextGeneration = executionContextGeneration;
    facts.encoding = encoding;
    facts.range = range;
    facts.allocationWidth = allocationWidth;
    facts.allocationHeight = allocationHeight;
    facts.format = format;
    facts.nativeHlg = nativeHlg;
    return m_state.Publish(facts);
  }

  [[nodiscard]] OutputPreparationProducerPublicationResult RetirePhysicalLifetime()
  {
    const auto snapshot = m_state.GetSnapshot();
    if (snapshot.publicationGeneration == 0 ||
        snapshot.facts.availability != OutputPreparationAvailability::AVAILABLE)
    {
      return {OutputPreparationProducerPublicationStatus::UNCHANGED,
              snapshot.publicationGeneration};
    }

    auto facts = snapshot.facts;
    facts.availability = OutputPreparationAvailability::INCOMPLETE;
    facts.executionContextGeneration = 0;
    facts.encoding = OutputEncoding::INVALID;
    facts.range.reset();
    facts.allocationWidth = 0;
    facts.allocationHeight = 0;
    return m_state.Publish(
        facts, OutputPreparationProducerPublicationMode::NEW_PHYSICAL_LIFETIME);
  }

  [[nodiscard]] OutputPreparationProducerPublicationResult RetirePhysicalLifetimeIfCurrent(
      const VideoRenderTargetPreparationProducerSnapshot& expected)
  {
    if (expected.publicationGeneration == 0 ||
        expected.facts.availability != OutputPreparationAvailability::AVAILABLE)
    {
      return {OutputPreparationProducerPublicationStatus::INVALID,
              expected.publicationGeneration};
    }

    auto facts = expected.facts;
    facts.availability = OutputPreparationAvailability::INCOMPLETE;
    facts.executionContextGeneration = 0;
    facts.encoding = OutputEncoding::INVALID;
    facts.range.reset();
    facts.allocationWidth = 0;
    facts.allocationHeight = 0;
    return m_state.PublishIfCurrent(
        expected, facts, OutputPreparationProducerPublicationMode::NEW_PHYSICAL_LIFETIME);
  }

  [[nodiscard]] VideoRenderTargetPreparationProducerSnapshot GetSnapshot() const
  {
    return m_state.GetSnapshot();
  }

private:
  OutputPreparationProducerState<VideoRenderTargetPreparationProducerFacts> m_state;
};

class OutputSurfacePreparationProducerOwner
{
public:
  [[nodiscard]] OutputPreparationProducerPublicationResult BeginPhysicalLifetime(
      OutputSurfaceEncoding encoding,
      OutputPreparationSupport nativeHlg = OutputPreparationSupport::UNSUPPORTED)
  {
    OutputSurfacePreparationProducerFacts facts;
    facts.availability = OutputPreparationAvailability::INCOMPLETE;
    facts.encoding = encoding;
    facts.nativeHlg = nativeHlg;
    return m_state.Publish(
        facts, OutputPreparationProducerPublicationMode::NEW_PHYSICAL_LIFETIME);
  }

  [[nodiscard]] OutputPreparationProducerPublicationResult PublishAvailable(
      OutputSurfaceEncoding encoding,
      uint8_t channelDepth,
      OutputColorRange range,
      OutputPreparationSupport nativeHlg = OutputPreparationSupport::UNSUPPORTED)
  {
    OutputSurfacePreparationProducerFacts facts;
    facts.availability = OutputPreparationAvailability::AVAILABLE;
    facts.encoding = encoding;
    facts.channelDepth = channelDepth;
    facts.range = range;
    facts.nativeHlg = nativeHlg;
    return m_state.Publish(facts);
  }

  [[nodiscard]] OutputPreparationProducerPublicationResult RetirePhysicalLifetime()
  {
    const auto snapshot = m_state.GetSnapshot();
    if (snapshot.publicationGeneration == 0 ||
        snapshot.facts.availability != OutputPreparationAvailability::AVAILABLE)
    {
      return {OutputPreparationProducerPublicationStatus::UNCHANGED,
              snapshot.publicationGeneration};
    }

    auto facts = snapshot.facts;
    facts.availability = OutputPreparationAvailability::INCOMPLETE;
    facts.channelDepth = 0;
    facts.range.reset();
    return m_state.Publish(
        facts, OutputPreparationProducerPublicationMode::NEW_PHYSICAL_LIFETIME);
  }

  [[nodiscard]] OutputSurfacePreparationProducerSnapshot GetSnapshot() const
  {
    return m_state.GetSnapshot();
  }

private:
  OutputPreparationProducerState<OutputSurfacePreparationProducerFacts> m_state;
};


class GuiCompositePreparationProducerOwner
{
public:
  [[nodiscard]] OutputPreparationProducerPublicationResult BeginPhysicalLifetime(
      GuiCompositeEncoding encoding,
      OutputPreparationSupport nativeHlg = OutputPreparationSupport::UNSUPPORTED)
  {
    GuiCompositePreparationProducerFacts facts;
    facts.availability = OutputPreparationAvailability::INCOMPLETE;
    facts.encoding = encoding;
    facts.nativeHlg = nativeHlg;
    return m_state.Publish(
        facts, OutputPreparationProducerPublicationMode::NEW_PHYSICAL_LIFETIME);
  }

  [[nodiscard]] OutputPreparationProducerPublicationResult PublishAvailable(
      GuiCompositeEncoding encoding,
      float sdrReferenceWhiteNits,
      OutputColorRange range,
      OutputPreparationSupport nativeHlg = OutputPreparationSupport::UNSUPPORTED,
      uint64_t preparedResourceGeneration = 0)
  {
    GuiCompositePreparationProducerFacts facts;
    facts.availability = OutputPreparationAvailability::AVAILABLE;
    facts.encoding = encoding;
    facts.sdrReferenceWhiteNits = sdrReferenceWhiteNits;
    facts.range = range;
    facts.nativeHlg = nativeHlg;
    facts.preparedResourceGeneration = preparedResourceGeneration;
    return m_state.Publish(facts);
  }

  [[nodiscard]] OutputPreparationProducerPublicationResult RetirePhysicalLifetime()
  {
    const auto snapshot = m_state.GetSnapshot();
    if (snapshot.publicationGeneration == 0 ||
        snapshot.facts.availability != OutputPreparationAvailability::AVAILABLE)
    {
      return {OutputPreparationProducerPublicationStatus::UNCHANGED,
              snapshot.publicationGeneration};
    }

    auto facts = snapshot.facts;
    facts.availability = OutputPreparationAvailability::INCOMPLETE;
    facts.encoding = GuiCompositeEncoding::SDR_DIRECT;
    facts.sdrReferenceWhiteNits = 0.0F;
    facts.range.reset();
    return m_state.Publish(
        facts, OutputPreparationProducerPublicationMode::NEW_PHYSICAL_LIFETIME);
  }

  [[nodiscard]] GuiCompositePreparationProducerSnapshot GetSnapshot() const
  {
    return m_state.GetSnapshot();
  }

private:
  OutputPreparationProducerState<GuiCompositePreparationProducerFacts> m_state;
};

} // namespace KODI::VIDEO
