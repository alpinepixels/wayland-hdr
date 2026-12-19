/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDVideoCodec.h"
#include "DVDVideoPP.h"
#include "FFmpegSecondaryContributorDecoder.h"
#include "PackedP7InputAdmissionQueue.h"
#include "PendingPrimaryContributorQueue.h"
#include "cores/VideoPlayer/DVDCodecs/DVDCodecs.h"
#include "cores/VideoPlayer/DVDStreamInfo.h"
#include "cores/VideoPlayer/VideoSelectionPolicy.h"
#include "rendering/GraphicsSessionAuthority.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavcodec/bsf.h>
#include <libavfilter/avfilter.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libswscale/swscale.h>
}

class CVideoBufferPoolFFmpeg;
struct VulkanDecodeSession;
class CDVDVideoCodecFFmpegTestAccess;

class CDVDVideoCodecFFmpeg : public CDVDVideoCodec, public ICallbackHWAccel
{
public:
  enum class PackedP7SecondaryProductionDecision
  {
    UNKNOWN,
    ENABLED,
    DISABLED,
  };

  enum class PackedP7PrimaryFilterStatus
  {
    READY,
    BACKPRESSURE,
    FAILED,
  };

  explicit CDVDVideoCodecFFmpeg(CProcessInfo &processInfo);
  ~CDVDVideoCodecFFmpeg() override;
  [[nodiscard]] bool SetPlaybackDecoderSelection(
      std::shared_ptr<const KODI::RENDERING::CGraphicsSessionAuthority> authority,
      const KODI::RENDERING::GraphicsSessionIdentity& session,
      StartupDecodeOverride requested,
      StartupDecodeOverride effective,
      KODI::VIDEO::SELECTION::PreferenceSource preferenceSource,
      std::vector<StartupDecodeOverride> orderedBackends);
  [[nodiscard]] static bool ShouldForcePackedP7SoftwarePrimary(
      const CDVDStreamInfo& hints,
      bool diagnosticEnabled) noexcept;
  [[nodiscard]] static bool IsPrimaryOnlyDecodeIntent(const CDVDStreamInfo& hints) noexcept;
  [[nodiscard]] static bool AllowsPrimaryOnlyPicturePublication(
      const CDVDStreamInfo& hints) noexcept;
  [[nodiscard]] static PackedP7SecondaryProductionDecision
  ResolvePackedP7SecondaryProductionDecision(
      const KODI::VIDEO::VideoSourceColorState& source) noexcept;
  bool Open(CDVDStreamInfo &hints, CDVDCodecOptions &options) override;
  bool AddData(const DemuxPacket &packet) override;
  void SetPictureEpoch(uint32_t epoch,
                       KODI::VIDEO::VideoLifecycleTransitionReason reason) override;
  void SetSourceContributorTimeline(
      uint64_t timelineGeneration,
      KODI::VIDEO::VideoLifecycleTransitionReason reason) override;
  void Reset() override;
  void Reopen() override;
  [[nodiscard]] bool
  RequestLowerResourceDecodeRoute() noexcept override;
  CDVDVideoCodec::VCReturn GetPicture(VideoPicture* pVideoPicture) override;
  const char* GetName() override { return m_name.c_str(); }; // m_name is never changed after open
  unsigned GetConvergeCount() override;
  unsigned GetAllowedReferences() override;
  bool GetCodecStats(double &pts, int &droppedFrames, int &skippedPics) override;
  void SetCodecControl(int flags) override;

  IHardwareDecoder* GetHWAccel() override;
  bool GetPictureCommon(VideoPicture* pVideoPicture) override;
  [[nodiscard]] std::optional<SecondaryVideoContributorFrame> TakeSecondaryContributor(
      const SourceContributorIdentity& primaryContributor);
  [[nodiscard]] bool RequiresExactEnhancementContributor(const VideoPicture& picture) const;
  [[nodiscard]] CDVDVideoCodec::VCReturn FinalizePictureForOutput(VideoPicture* picture);
  [[nodiscard]] CDVDVideoCodec::VCReturn ReleaseCompletedPendingPrimary(
      VideoPicture* picture);
  //! Release retained primaries once enhancement input has ended. Never
  //! waits: a head whose enhancement can no longer arrive is resolved.
  [[nodiscard]] CDVDVideoCodec::VCReturn ReleasePendingPrimariesAtEnd(VideoPicture* picture,
                                                                      bool primaryEnded);
  //! Report end of stream only after retained primaries have been released.
  [[nodiscard]] CDVDVideoCodec::VCReturn ReturnEndOfStream(VideoPicture* picture);
  //! \return true when the secondary decoder has failed closed for this
  //! stream; the first observation is reported and ends secondary input.
  bool ObserveSecondaryContributorFailure();
  [[nodiscard]] bool IsEnhancementDecodeUnavailable() const noexcept;
  void InvalidatePendingPrimaryContributors(
      uint64_t activeTimelineGeneration,
      KODI::VIDEO::VideoLifecycleTransitionReason reason);
  void ConfigurePendingPrimaryCapacity() noexcept;
  [[nodiscard]] std::size_t PackedP7CodecInputLeadBound() const noexcept;
  void ConfigurePackedP7InputAdmissionCapacity() noexcept;
  void ConfigureSecondaryContributorMailboxCapacity() noexcept;
  void UpdateSecondaryContributorProduction(
      const KODI::VIDEO::VideoSourceColorState& source) noexcept;
  void InvalidatePackedP7InputAdmissions(
      KODI::VIDEO::VideoLifecycleTransitionReason reason) noexcept;
  void LogPackedP7DecoderCapacity(
      KODI::VIDEO::VideoLifecycleTransitionReason reason) const;
  [[nodiscard]] bool PumpPackedP7PrimaryInputAdmissions();
  [[nodiscard]] bool InitializePackedP7PrimarySplitter(const AVCodecParameters& input);
  void ResetPackedP7PrimarySplitter() noexcept;
  [[nodiscard]] PackedP7PrimaryFilterStatus FilterPackedP7Primary(
      PackedP7InputAdmissionQueue::Admission& admission);
  [[nodiscard]] bool SubmitPackedP7Secondary(
      PackedP7InputAdmissionQueue::Admission& admission);
  void LogPackedP7PendingProgress() const;
  [[nodiscard]] std::size_t GetPendingPrimaryContributorDepth() const noexcept
  {
    return m_pendingPrimaryContributors.Size();
  }

protected:
  void Dispose();
  CDVDVideoCodec::VCReturn HandleHwFatal();
  static enum AVPixelFormat GetFormat(struct AVCodecContext * avctx, const AVPixelFormat * fmt);
  [[nodiscard]] virtual std::vector<std::string> GetHardwareAccelIdsForFormat() const;
  [[nodiscard]] virtual IHardwareDecoder* CreateHardwareAccelForFormat(const std::string& id,
                                                                       AVPixelFormat fmt);

  int  FilterOpen(const std::string& filters, bool scale);
  void FilterClose();
  CDVDVideoCodec::VCReturn FilterProcess(AVFrame* frame);
  void SetFilters();
  void UpdateName();
  bool SetPictureParams(VideoPicture* pVideoPicture);
  [[nodiscard]] StartupDecodeOverride GetPlaybackDecodePreference() const;

  bool HasHardware() { return m_pHardware != nullptr; }
  void SetHardware(IHardwareDecoder *hardware);

  AVFrame* m_pFrame = nullptr;;
  AVFrame* m_pDecodedFrame = nullptr;;
  AVCodecContext* m_pCodecContext = nullptr;;
  std::unique_ptr<SecondaryVideoContributorMailbox> m_secondaryContributorMailbox;
  std::unique_ptr<FFmpegSecondaryContributorDecoder> m_secondaryContributorDecoder;
  AVBSFContext* m_primaryP7Splitter{nullptr};
  PackedP7InputAdmissionQueue m_packedP7InputAdmissions;
  PendingPrimaryContributorQueue m_pendingPrimaryContributors;
  std::optional<FFmpegSecondaryContributorDecoderStatus> m_secondaryContributorFailure;
  bool m_secondaryContributorAssociationLogged{false};
  bool m_enhancementDecodeFailureReported{false};
  uint64_t m_secondaryInputsSincePending{0};
  bool m_primaryDrainDeferredLogged{false};
  bool m_primaryP7FilterFailed{false};
  bool m_diagnosticP7SoftwarePrimary{false};
  bool m_secondaryContributorProductionEnabled{false};
  KODI::VIDEO::VideoLifecycleTransitionReason m_secondaryContributorTransitionReason{
      KODI::VIDEO::VideoLifecycleTransitionReason::UNKNOWN};
  std::shared_ptr<CVideoBufferPoolFFmpeg> m_videoBufferPool;

  std::unique_ptr<VulkanDecodeSession> m_vulkanDecodeSession;
  bool m_disableVulkanForOpen{false};
  bool m_integratedPlaybackSelection{false};
  bool m_softwareOnlyConsumer{false};
  std::shared_ptr<const KODI::RENDERING::CGraphicsSessionAuthority> m_graphicsSessionAuthority;
  std::optional<KODI::RENDERING::GraphicsSessionIdentity> m_graphicsSession;
  StartupDecodeOverride m_requestedPlaybackDecodePreference{StartupDecodeOverride::AUTO};
  StartupDecodeOverride m_playbackDecodePreference{StartupDecodeOverride::AUTO};
  KODI::VIDEO::SELECTION::PreferenceSource m_decodePreferenceSource{
      KODI::VIDEO::SELECTION::PreferenceSource::DEFAULT};
  std::vector<StartupDecodeOverride> m_decoderBackendOrder;
  std::optional<StartupDecodeOverride> m_selectedDecoderBackend;
  AVPixelFormat m_selectedDecoderPixelFormat{AV_PIX_FMT_NONE};

  std::string m_filters;
  std::string m_filters_next;
  AVFilterGraph* m_pFilterGraph = nullptr;
  AVFilterContext* m_pFilterIn = nullptr;
  AVFilterContext* m_pFilterOut = nullptr;;
  AVFrame* m_pFilterFrame = nullptr;;
  bool m_filterEof = false;
  bool m_eof = false;

  std::unique_ptr<IDVDVideoPP> m_postProc;

  int m_iPictureWidth = 0;
  int m_iPictureHeight = 0;
  int m_iScreenWidth = 0;
  int m_iScreenHeight = 0;
  int m_iOrientation = 0;// orientation of the video in degrees counter clockwise

  std::string m_name;
  int m_decoderState;
  int m_hwFailedCount = 0;
  IHardwareDecoder *m_pHardware = nullptr;
  int m_iLastKeyframe = 0;
  double m_dts = DVD_NOPTS_VALUE;
  bool m_started = false;
  bool m_startedInput = false;
  std::vector<AVPixelFormat> m_formats;
  double m_decoderPts = DVD_NOPTS_VALUE;
  uint32_t m_pictureEpoch{0};
  int m_skippedDeint = 0;
  int m_droppedFrames = 0;
  bool m_requestSkipDeint = false;
  int m_codecControlFlags = 0;
  bool m_interlaced = false;
  double m_DAR = 1.0;
  CDVDStreamInfo m_hints;
  CDVDCodecOptions m_options;

  struct CDropControl
  {
    CDropControl();
    void Reset(bool init);
    void Process(int64_t pts, bool drop);

    int64_t m_lastPTS;
    int64_t m_diffPTS;
    int m_count;
    enum
    {
      INIT,
      VALID
    } m_state;
  } m_dropCtrl;

  friend class CDVDVideoCodecFFmpegTestAccess;
};

//! Narrow test access that invokes the actual FFmpeg callback with a controlled context/owner.
//! This does not provide a production route to fabricate a Vulkan decode session.
class CDVDVideoCodecFFmpegTestAccess
{
public:
  enum class DecoderStateForTesting
  {
    NONE,
    SW_SINGLE,
    HW_SINGLE,
    HW_FAILED,
    SW_MULTI
  };

  [[nodiscard]] static AVPixelFormat GetFormat(AVCodecContext* avctx,
                                               const AVPixelFormat* formats);
  static void SetVulkanDecodeSessionEligible(CDVDVideoCodecFFmpeg& codec, bool eligible);
  static void SetHints(CDVDVideoCodecFFmpeg& codec, const CDVDStreamInfo& hints);
  static void SetPackedFelContributorReady(CDVDVideoCodecFFmpeg& codec, bool ready);
  [[nodiscard]] static bool AllocateOwnedCodecContext(CDVDVideoCodecFFmpeg& codec,
                                                       const AVCodec* decoder);
  static void InstallCallback(AVCodecContext* avctx, CDVDVideoCodecFFmpeg& codec);
  [[nodiscard]] static std::optional<StartupDecodeOverride> SelectedBackend(
      const CDVDVideoCodecFFmpeg& codec);
  [[nodiscard]] static AVPixelFormat SelectedPixelFormat(const CDVDVideoCodecFFmpeg& codec);
  [[nodiscard]] static bool HasVulkanDecodeSession(const CDVDVideoCodecFFmpeg& codec);
  [[nodiscard]] static bool VulkanDecodeSessionSelected(const CDVDVideoCodecFFmpeg& codec);
  static void SetDecoderState(CDVDVideoCodecFFmpeg& codec, DecoderStateForTesting state);
  [[nodiscard]] static DecoderStateForTesting GetDecoderState(
      const CDVDVideoCodecFFmpeg& codec);
  [[nodiscard]] static int PrepareReceive(CDVDVideoCodecFFmpeg& codec, AVCodecID codecId);
  [[nodiscard]] static CDVDVideoCodec::VCReturn Receive(CDVDVideoCodecFFmpeg& codec);
};
