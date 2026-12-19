/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "FFmpegVideoPacket.h"
#include "LayeredDisplayAssociation.h"
#include "LayeredRecoveryQualification.h"
#include "cores/VideoPlayer/VideoLifecycleTransitionReason.h"
#include "cores/VideoPlayer/SecondaryVideoContributor.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <map>
#include <optional>
#include <set>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavcodec/bsf.h>
}

enum class FFmpegSecondaryContributorDecoderStatus
{
  READY,
  DUPLICATE_SUBMISSION,
  CAPABILITY_UNAVAILABLE,
  INITIALIZATION_FAILED,
  INVALID_PACKET,
  STALE_TIMELINE,
  DECODER_ERROR,
  OUTPUT_BACKPRESSURED,
};

/*! \brief Stable diagnostic name for a secondary-contributor qualification result.
 *
 * The value describes a local decoder/ownership boundary only. It neither
 * creates an association nor grants presentation authority.
 */
[[nodiscard]] constexpr const char* FFmpegSecondaryContributorDecoderStatusName(
    FFmpegSecondaryContributorDecoderStatus status) noexcept
{
  switch (status)
  {
    case FFmpegSecondaryContributorDecoderStatus::READY:
      return "ready";
    case FFmpegSecondaryContributorDecoderStatus::DUPLICATE_SUBMISSION:
      return "duplicate-submission";
    case FFmpegSecondaryContributorDecoderStatus::CAPABILITY_UNAVAILABLE:
      return "capability-unavailable";
    case FFmpegSecondaryContributorDecoderStatus::INITIALIZATION_FAILED:
      return "initialization-failed";
    case FFmpegSecondaryContributorDecoderStatus::INVALID_PACKET:
      return "invalid-packet";
    case FFmpegSecondaryContributorDecoderStatus::STALE_TIMELINE:
      return "stale-timeline";
    case FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR:
      return "decoder-error";
    case FFmpegSecondaryContributorDecoderStatus::OUTPUT_BACKPRESSURED:
      return "output-backpressured";
  }
  return "unknown";
}

/*! \brief Decoder-lifetime admission ledger for exact source contributors.
 *
 * A contributor is reserved before secondary splitter submission so a primary
 * decoder retry cannot submit it again. A splitter rejection releases that
 * reservation. This guard intentionally uses only SourceContributorIdentity;
 * it never uses timestamps or decode order.
 */
class FFmpegSecondaryContributorSubmissionGuard
{
public:
  enum class Result
  {
    ACCEPTED,
    DUPLICATE_IDENTITY,
  };

  [[nodiscard]] Result Record(const SourceContributorIdentity& identity)
  {
    return m_submittedIdentities.insert(identity).second ? Result::ACCEPTED
                                                          : Result::DUPLICATE_IDENTITY;
  }

  void Forget(const SourceContributorIdentity& identity)
  {
    m_submittedIdentities.erase(identity);
  }

  [[nodiscard]] bool Contains(const SourceContributorIdentity& identity) const noexcept
  {
    return m_submittedIdentities.contains(identity);
  }

  void Reset() noexcept { m_submittedIdentities.clear(); }

private:
  struct IdentityLess
  {
    [[nodiscard]] bool operator()(const SourceContributorIdentity& lhs,
                                  const SourceContributorIdentity& rhs) const noexcept
    {
      return lhs.packetSequence < rhs.packetSequence ||
             (lhs.packetSequence == rhs.packetSequence &&
              lhs.timelineGeneration < rhs.timelineGeneration);
    }
  };

  std::set<SourceContributorIdentity, IdentityLess> m_submittedIdentities;
};

struct SourceContributorIdentityLess
{
  [[nodiscard]] bool operator()(const SourceContributorIdentity& lhs,
                                const SourceContributorIdentity& rhs) const noexcept
  {
    return lhs.packetSequence < rhs.packetSequence ||
           (lhs.packetSequence == rhs.packetSequence &&
            lhs.timelineGeneration < rhs.timelineGeneration);
  }
};

class FFmpegSecondaryContributorDecoder
{
public:
  explicit FFmpegSecondaryContributorDecoder(SecondaryVideoContributorMailbox& mailbox)
    : m_mailbox(mailbox)
  {
  }
  ~FFmpegSecondaryContributorDecoder();

  FFmpegSecondaryContributorDecoder(const FFmpegSecondaryContributorDecoder&) = delete;
  FFmpegSecondaryContributorDecoder& operator=(const FFmpegSecondaryContributorDecoder&) = delete;

  [[nodiscard]] static bool IsDoviSplitElAvailable() noexcept;
  [[nodiscard]] FFmpegSecondaryContributorDecoderStatus Initialize(const AVCodecParameters& input,
                                                                    AVRational timeBase,
                                                                    AVBufferRef* hardwareDevice = nullptr);
  [[nodiscard]] FFmpegSecondaryContributorDecoderStatus Submit(OwnedFFmpegVideoPacket packet);
  [[nodiscard]] bool HasReservedSubmission(
      const SourceContributorIdentity& identity) const noexcept
  {
    return m_submissionGuard.Contains(identity);
  }
  void LogDecoderCapacity(KODI::VIDEO::VideoLifecycleTransitionReason reason) const;
  [[nodiscard]] std::size_t GetOutputLeadBound() const noexcept
  {
    return m_decoder ? static_cast<std::size_t>(std::max(m_decoder->has_b_frames, 0) +
                                                 std::max(m_decoder->delay, 0))
                     : 0;
  }
  void SetActiveDecoderEpoch(uint32_t activeDecoderEpoch) noexcept;
  [[nodiscard]] uint32_t GetActiveDecoderEpoch() const noexcept { return m_activeDecoderEpoch; }
  void SetActiveTimeline(uint64_t activeTimelineGeneration) noexcept;
  void Reset(uint64_t activeTimelineGeneration) noexcept;
  [[nodiscard]] std::optional<SecondaryVideoContributorFrame> TakeContributor();
  [[nodiscard]] FFmpegSecondaryContributorDecoderStatus RetryPendingContributor() noexcept;
  /*! \brief Signal end of enhancement input and drain the decoder to its end.
   *
   * Resumable: output backpressure returns OUTPUT_BACKPRESSURED and a later
   * call continues from the same point. Once the decoder has reported its end
   * every decoded enhancement picture has been offered to the mailbox. A
   * lifecycle Reset() or timeline change starts a new stream.
   */
  [[nodiscard]] FFmpegSecondaryContributorDecoderStatus FinishStream() noexcept;
  //! True once end of input has been signalled for the current stream.
  [[nodiscard]] bool HasInputEnded() const noexcept { return m_splitterEndSignalled; }
  //! True once every decoded enhancement picture of the stream has been offered.
  [[nodiscard]] bool HasStreamEnded() const noexcept { return m_streamEnded; }
  //! True after a decoder failure until the next lifecycle reset.
  [[nodiscard]] bool HasFailedClosed() const noexcept { return m_failedClosed; }
  //! No further enhancement picture will be produced for the current stream.
  [[nodiscard]] bool IsTerminal() const noexcept { return m_failedClosed || m_streamEnded; }
  //! Monotonic count of decoded contributors the mailbox has accepted. A change
  //! proves output progress even when the mailbox depth is unchanged.
  [[nodiscard]] uint64_t ContributorsDelivered() const noexcept { return m_contributorsDelivered; }
  [[nodiscard]] bool HasPendingDecodedContributor() const noexcept
  {
    return m_pendingContributor.has_value();
  }
  [[nodiscard]] std::optional<LayeredRecoveryFact> GetLayeredRecoveryFact(
      const SourceContributorIdentity& identity,
      uint32_t decoderEpoch) const noexcept;
  [[nodiscard]] LayeredRecoveryState GetLayeredRecoveryState() const noexcept
  {
    // Once contributors are associated by display position, the only primary
    // that may be retired is one this decoder declared to have no enhancement
    // picture. That is the unresolved, not-recoverable case of the existing
    // retirement contract; per-packet recovery phases no longer describe the
    // picture a primary is waiting for.
    return m_displayAssociation.IsDiverged() ? LayeredRecoveryState::UNRESOLVED
                                             : m_layeredRecoveryState;
  }
  [[nodiscard]] LayeredDisplayAssociation::State GetDisplayAssociationState() const noexcept
  {
    return m_displayAssociation.GetState();
  }
  void AdvanceLayeredRecoveryState(const SourceContributorIdentity& identity,
                                   uint32_t decoderEpoch,
                                   const std::optional<LayeredRecoveryFact>& fact) noexcept;
  void ForgetLayeredRecoveryFact(const SourceContributorIdentity& identity,
                                 uint32_t decoderEpoch) noexcept;

  // This is the sole decoded-frame admission boundary and is public for focused
  // tests. It never creates a VideoPicture or presentation identity.
  [[nodiscard]] FFmpegSecondaryContributorDecoderStatus AdmitDecodedFrame(
      OwnedSecondaryVideoContributorFrame frame);

private:
  friend class FFmpegSecondaryContributorDecoderTestAccess;

  static AVPixelFormat GetVulkanFormat(AVCodecContext* context, const AVPixelFormat* formats);
  static AVPixelFormat GetVaapiFormat(AVCodecContext* context, const AVPixelFormat* formats);

  struct FfmpegOperations
  {
    int (*bsfSendPacket)(AVBSFContext*, AVPacket*){av_bsf_send_packet};
    int (*bsfReceivePacket)(AVBSFContext*, AVPacket*){av_bsf_receive_packet};
    int (*codecSendPacket)(AVCodecContext*, const AVPacket*){avcodec_send_packet};
    int (*codecReceiveFrame)(AVCodecContext*, AVFrame*){avcodec_receive_frame};
    void (*bsfFlush)(AVBSFContext*){av_bsf_flush};
    void (*codecFlush)(AVCodecContext*){avcodec_flush_buffers};
  };

  struct InFlightFilteredPacket
  {
    enum class SubmissionState
    {
      READY_FOR_DECODER,
      DECODER_BACKPRESSURE,
    };

    OwnedFFmpegVideoPacket packet;
    SourceContributorIdentity contributor;
    uint32_t decoderEpoch{0};
    SubmissionState state{SubmissionState::READY_FOR_DECODER};
  };

  [[nodiscard]] FFmpegSecondaryContributorDecoderStatus Drain();
  [[nodiscard]] FFmpegSecondaryContributorDecoderStatus DrainDecodedFrames();
  [[nodiscard]] FFmpegSecondaryContributorDecoderStatus SubmitInFlightFilteredPacket();
  [[nodiscard]] FFmpegSecondaryContributorDecoderStatus DeliverPendingContributor() noexcept;
  [[nodiscard]] FFmpegSecondaryContributorDecoderStatus FailClosed(
      FFmpegSecondaryContributorDecoderStatus status) noexcept;
  void ReleaseInFlightPacket() noexcept { m_inFlightPacket.reset(); }
  [[nodiscard]] FFmpegSecondaryContributorDecoderStatus EnsureTimeline(
      const SourceContributorIdentity& identity);
  [[nodiscard]] LayeredRecoveryFact RecordLayeredRecoveryFact(
      const AVPacket& packet,
      const FFmpegVideoPacketProvenance& provenance);
  void InvalidateLayeredRecoveryFacts() noexcept;
  void ClearEndOfStream() noexcept;
  //! \return false when already delivered associations can no longer be
  //! trusted and the caller must fail closed.
  [[nodiscard]] bool AcceptDisplayAssociationOutcome(LayeredDisplayAssociation::Outcome outcome,
                                                     LayeredDisplayAssociation::Reason reason,
                                                     const SourceContributorIdentity& identity,
                                                     const char* boundary) noexcept;

  SecondaryVideoContributorMailbox& m_mailbox;
  AVBSFContext* m_splitter{nullptr};
  int m_enhancementNalLengthSize{0};
  bool m_enhancementConfigurationUsable{false};
  AVCodecContext* m_decoder{nullptr};
  AVRational m_timeBase{0, 1};
  int m_lastOutputFormat{AV_PIX_FMT_NONE};
  uint32_t m_activeDecoderEpoch{0};
  uint64_t m_inputsSinceReset{0};
  FFmpegSecondaryContributorSubmissionGuard m_submissionGuard;
  std::optional<InFlightFilteredPacket> m_inFlightPacket;
  FfmpegOperations m_operations;
  bool m_bsfInputPending{false};
  bool m_failedClosed{false};
  bool m_splitterEndSignalled{false};
  bool m_decoderEndSignalled{false};
  bool m_streamEnded{false};
  uint64_t m_contributorsDelivered{0};
  std::optional<SecondaryVideoContributorFrame> m_pendingContributor;
  LayeredRecoveryState m_layeredRecoveryState{LayeredRecoveryState::UNRESOLVED};
  std::map<SourceContributorIdentity, LayeredRecoveryFact, SourceContributorIdentityLess>
      m_layeredRecoveryFacts;
  //! Reset with every decoder flush; owns the display-position association of
  //! this decoder's output for streams whose layers are ordered differently.
  LayeredDisplayAssociation m_displayAssociation;
};
