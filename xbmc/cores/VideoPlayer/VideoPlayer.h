/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/VideoSettingsPlaybackState.h"
#include "cores/VideoPlayer/VideoPresentationInfo.h"

#include "DVDClock.h"
#include "DVDMessageQueue.h"
#include "Edl.h"
#include "FileItem.h"
#include "IVideoPlayer.h"
#include "PlaybackOutputAdmission.h"
#include "VideoLifecycleTransitionReason.h"
#include "VideoPlayerAudioID3.h"
#include "VideoPlayerRadioRDS.h"
#include "VideoPlayerSubtitle.h"
#include "VideoPlayerTeletext.h"
#include "cores/IPlayer.h"
#include "cores/MenuType.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "guilib/DispResource.h"
#include "threads/Event.h"
#include "threads/SystemClock.h"
#include "threads/Thread.h"
#include "windowing/WinSystem.h"
#include "utils/LanguageTag.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

struct SPlayerState
{
  SPlayerState() { Clear(); }
  bool IsCachingForGui() const { return !isInMenu && caching; }
  int CacheLevelForGui() const { return static_cast<int>(cache_level * 100); }
  enum class GuiCacheChange
  {
    NONE,
    ROUTINE_LEVEL,
    IMMEDIATE,
  };
  GuiCacheChange ClassifyGuiCacheChange(const SPlayerState& other) const
  {
    // Capability and chapter consumers must not share the deferrable
    // cache-level notification, including when both change in one publication.
    if (canseek != other.canseek || canpause != other.canpause ||
        cantempo != other.cantempo || chapter != other.chapter ||
        chapters != other.chapters ||
        IsCachingForGui() != other.IsCachingForGui())
      return GuiCacheChange::IMMEDIATE;
    if (CacheLevelForGui() == other.CacheLevelForGui())
      return GuiCacheChange::NONE;
    // A percentage change during buffering or menu playback retains the
    // existing immediate GUI notification contract.
    return !caching && !other.caching && !isInMenu && !other.isInMenu
               ? GuiCacheChange::ROUTINE_LEVEL
               : GuiCacheChange::IMMEDIATE;
  }
  bool GuiCacheStateDiffers(const SPlayerState& other) const
  {
    return ClassifyGuiCacheChange(other) != GuiCacheChange::NONE;
  }
  void Clear()
  {
    timestamp = 0;
    time = 0;
    startTime = 0;
    timeMin = 0;
    timeMax = 0;
    time_offset = 0;
    dts = DVD_NOPTS_VALUE;
    player_state  = "";
    isInMenu = false;
    menuType = MenuType::NONE;
    chapter = 0;
    chapters.clear();
    rawChapters.clear();
    m_bookmarks.clear();
    canpause = false;
    canseek = false;
    cantempo = false;
    caching = false;
    cache_bytes = 0;
    cache_level = 0.0;
    cache_offset = 0.0;
    cache_time = 0.0;
    lastSeek = 0;
    streamsReady = false;
  }

  double timestamp;         // last time of update
  double lastSeek;          // time of last seek
  double time_offset;       // difference between time and pts

  double time;              // current playback time
  double timeMax;
  double timeMin;
  time_t startTime;
  double dts;               // last known dts

  std::string player_state; // full player state
  bool isInMenu;
  MenuType menuType;
  bool streamsReady;

  // 1-based current chapter, numbered among the chapters visible to the user (i.e. excluding
  // chapters fully hidden by an EDL cut). <=0 means no chapter / unknown
  int chapter;
  // name and start timestamp of chapters visible to the user (chapters fully contained within
  // an EDL cut are omitted).
  std::vector<std::pair<std::string, std::chrono::milliseconds>> chapters;
  // for each entry in `chapters`, the corresponding 1-based chapter index reported by the
  // demuxer/inputstream, used to translate a visible chapter number back to a seekable one.
  std::vector<int> rawChapters;
  // position of the bookmarks
  std::vector<std::chrono::milliseconds> m_bookmarks;

  bool canpause;            // pvr: can pause the current playing item
  bool canseek;             // pvr: can seek in the current playing item
  bool cantempo;
  bool caching;

  int64_t cache_bytes; // number of bytes current's cached
  double cache_level; // current cache level
  double cache_offset; // percentage of file ahead of current position
  double cache_time; // estimated playback time of current cached bytes
};

class CDVDInputStream;

class CDVDDemux;
class CDemuxStreamVideo;
class CDemuxStreamAudio;
class CStreamInfo;
class CDVDDemuxCC;
class CVideoPlayer;

#define DVDSTATE_NORMAL           0x00000001 // normal dvd state
#define DVDSTATE_STILL            0x00000002 // currently displaying a still frame
#define DVDSTATE_WAIT             0x00000003 // waiting for demuxer read error
#define DVDSTATE_SEEK             0x00000004 // we are finishing a seek request

class CCurrentStream
{
public:
  int64_t demuxerId; // demuxer's id of current playing stream
  int id;     // id of current playing stream
  int source;
  double dts;    // last dts from demuxer, used to find discontinuities
  double dur;    // last frame expected duration
  int dispTime; // display time from input stream
  CDVDStreamInfo hint;   // stream hints, used to notice stream changes
  void* stream; // pointer or integer, identifying stream playing. if it changes stream changed
  int changes; // remembered counter from stream to track codec changes
  bool inited;
  unsigned int packets;
  IDVDStreamPlayer::ESyncState syncState;
  double starttime;
  bool starttimePending;
  double cachetime;
  double cachetotal;
  const StreamType type;
  const int player;
  // stuff to handle starting after seek
  double startpts;
  double lastdts;

  enum
  {
    AV_SYNC_NONE,
    AV_SYNC_CHECK,
    AV_SYNC_CONT,
    AV_SYNC_FORCE
  } avsync;

  CCurrentStream(StreamType t, int i)
    : type(t)
    , player(i)
  {
    Clear();
  }

  void Clear()
  {
    id = -1;
    demuxerId = -1;
    source = STREAM_SOURCE_NONE;
    dts = DVD_NOPTS_VALUE;
    dur = DVD_NOPTS_VALUE;
    hint.Clear();
    stream = NULL;
    changes = 0;
    inited = false;
    packets = 0;
    syncState = IDVDStreamPlayer::SYNC_STARTING;
    starttime = DVD_NOPTS_VALUE;
    starttimePending = false;
    startpts = DVD_NOPTS_VALUE;
    lastdts = DVD_NOPTS_VALUE;
    avsync = AV_SYNC_FORCE;
  }

  double dts_end()
  {
    if(dts == DVD_NOPTS_VALUE)
      return DVD_NOPTS_VALUE;
    if(dur == DVD_NOPTS_VALUE)
      return dts;
    return dts + dur;
  }
};

//------------------------------------------------------------------------------
// selection streams
//------------------------------------------------------------------------------
struct SelectionStream
{
  StreamType type = StreamType::NONE;
  int type_index = 0;
  std::string filename;
  std::string filename2;  // for vobsub subtitles, 2 files are necessary (idx/sub)
  KODI::UTILS::CLanguageTag language;
  std::string name;
  StreamFlags flags = StreamFlags::FLAG_NONE;
  int source = 0;
  int id = 0;
  int64_t demuxerId = -1;
  std::string codec;
  std::string codecDesc;
  AVCodecID codecId = AV_CODEC_ID_NONE;
  int profile = AV_PROFILE_UNKNOWN;
  int channels = 0;
  int bitrate = 0;
  int width = 0;
  int height = 0;
  CRect SrcRect;
  CRect DestRect;
  CRect VideoRect;
  std::string stereo_mode;
  float aspect_ratio = 0.0f;
  StreamHdrType hdrType = StreamHdrType::HDR_TYPE_NONE;
  AVDOVIDecoderConfigurationRecord dovi{};
  uint32_t fpsScale{0};
  uint32_t fpsRate{0};
};

class CSelectionStreams
{
public:
  CSelectionStreams() = default;

  int TypeIndexOf(StreamType type, int source, int64_t demuxerId, int id) const;
  int CountTypeOfSource(StreamType type, StreamSource source) const;
  int CountType(StreamType type) const;
  SelectionStream& Get(StreamType type, int index);
  const SelectionStream& Get(StreamType type, int index) const;
  bool Get(StreamType type, StreamFlags flag, SelectionStream& out);
  bool Contains(StreamType type, int source, int64_t demuxerId, int id) const;
  void Clear(StreamType type, StreamSource source);
  int Source(StreamSource source, const std::string& filename);
  void Update(SelectionStream& s);
  void Update(const std::shared_ptr<CDVDInputStream>& input, CDVDDemux* demuxer);
  void Update(const std::shared_ptr<CDVDInputStream>& input,
              CDVDDemux* demuxer,
              const std::string& filename2);

  std::vector<SelectionStream> Get(StreamType type);
  template<typename Compare> std::vector<SelectionStream> Get(StreamType type, Compare compare)
  {
    std::vector<SelectionStream> streams = Get(type);
    std::stable_sort(streams.begin(), streams.end(), std::move(compare));
    return streams;
  }

  std::vector<SelectionStream> m_Streams;

protected:
  SelectionStream m_invalid;
};

//------------------------------------------------------------------------------
// main class
//------------------------------------------------------------------------------

struct CacheInfo
{
  double level; // current cache level
  double offset; // percentage of file ahead of current position
  double time; // estimated playback time of current cached bytes
  bool valid;
};

class CProcessInfo;
class CJobQueue;

class CVideoPlayer : public IPlayer, public CThread, public IVideoPlayer,
                     public IDispResource, public IRenderLoop, public IRenderMsg
{
  enum class UpdateStreamDetails : bool
  {
    UPDATE_IF_FLAGGED,
    ALWAYS_UPDATE
  };

public:
  explicit CVideoPlayer(IPlayerCallback& callback);
  ~CVideoPlayer() override;
  bool OpenFile(const CFileItem& file, const CPlayerOptions &options) override;
  bool CloseFile(bool reopen = false) override;
  bool HasPendingRendererShutdown() const { return !m_renderManager.IsPlaybackStartAllowed(); }
  bool CanRetryRendererShutdown() const { return m_renderManager.CanRetryTerminalOutputDetach(); }
  bool IsPlaying() const override;
  void StopThread(bool bWait = true) override;
  void Pause() override;
  bool HasVideo() const override;
  bool HasAudio() const override;
  bool HasRDS() const override;
  bool HasID3() const override;
  bool IsPassthrough() const override;
  bool CanSeek() const override;
  void Seek(bool bPlus, bool bLargeStep, bool bChapterOverride) override;
  bool SeekScene(Direction seekDirection) override;
  void SeekPercentage(float iPercent) override;
  float GetCachePercentage() const override;

  void SetDynamicRangeCompression(long drc) override;
  bool CanPause() const override;
  void SetAVDelay(float fValue = 0.0f) override;
  float GetAVDelay() override;
  bool IsInMenu() const override;

  /*!
   * \brief Get the supported menu type
   * \return The supported menu type
  */
  MenuType GetSupportedMenuType() const override;

  void SetSubTitleDelay(float fValue = 0.0f) override;
  float GetSubTitleDelay() override;
  int GetSubtitleCount() const override;
  int GetSubtitle() override;
  void GetSubtitleStreamInfo(int index, SubtitleStreamInfo& info) const override;
  void SetSubtitle(int iStream) override;
  bool GetSubtitleVisible() const override;
  void SetSubtitleVisible(bool bVisible) override;

  /*!
   * \brief Set the subtitle vertical position,
   * it depends on current screen resolution
   * \param value The subtitle position in pixels
   * \param save If true, the value will be saved to resolution info
   */
  void SetSubtitleVerticalPosition(const int value, bool save) override;

  void AddSubtitle(const std::string& strSubPath) override;

  int GetAudioStreamCount() const override;
  int GetAudioStream() override;
  void SetAudioStream(int iStream) override;

  int GetVideoStream() const override;
  int GetVideoStreamCount() const override;
  void GetVideoStreamInfo(int streamId, VideoStreamInfo& info) const override;
  void SetVideoStream(int iStream) override;

  int GetPrograms(std::vector<ProgramInfo>& programs) override;
  void SetProgram(int progId) override;
  int GetProgramsCount() const override;

  std::shared_ptr<TextCacheStruct_t> GetTeletextCache() override;
  bool HasTeletextCache() const override;
  void LoadPage(int p, int sp, unsigned char* buffer) override;

  int GetChapterCount() const override;
  int GetChapter() const override;
  void GetChapterName(std::string& strChapterName, int chapterIdx = -1) const override;
  int64_t GetChapterPos(int chapterIdx = -1) const override; // chapter start ts in seconds
  int  SeekChapter(int iChapter) override;
  std::vector<std::chrono::milliseconds> GetBookmarks() const override;
  bool HasBookmarks() const;
  void SetBookmarks(const std::vector<std::chrono::milliseconds>& bookmarks) override;

  void SeekTime(int64_t iTime) override;
  bool SeekTimeRelative(int64_t iTime) override;
  void SetSpeed(float speed) override;
  void OnAudioOutputSettingsChanged(uint64_t generation = 0) override;
  void SetTempo(float tempo) override;
  bool SupportsTempo() const override;
  void FrameAdvance(int frames) override;
  bool OnAction(const CAction &action) override;

  void GetAudioStreamInfo(int index, AudioStreamInfo& info) const override;

  std::string GetPlayerState() override;
  bool SetPlayerState(const std::string& state) override;

  void FrameMove() override;
  bool ProgressOwnerVideoSelection(const CRenderManager* manager,
                                   const KODI::VIDEO::VideoSelectionDeadline& observation) override;
  bool ProgressOwnerVideoSelectionAt(
      const CRenderManager* manager,
      const KODI::VIDEO::VideoSelectionDeadline& observation,
      std::chrono::steady_clock::time_point now) override;
  void ProgressOwnerVideoAdmission();
  bool ProgressOwnerReadyVideoSelection();
  void ProgressOwnerVideoConfiguration();
  void ProgressOwnerMediaMaintenance();
  void ProgressOwnerProcessingReexecution();
  // True only when a pending retirement obligation admits a service attempt.
  // A true result does not imply physical release completed.
  bool ProgressOwnerRendererRetirement();
  void Render(bool clear, uint32_t alpha = 255, bool gui = true) override;
  bool FlushRenderer(const RenderFlushRequest& request) override;
  void SetRenderViewMode(int mode, float zoom, float par, float shift, bool stretch) override;
  float GetRenderAspectRatio() const override;
  void GetRects(CRect& source, CRect& dest, CRect& view) const override;
  unsigned int GetOrientation() const override;
  void TriggerUpdateResolution() override;
  bool IsRenderingVideo() const override;
  bool HasVisibleOverlay() const override;
  [[nodiscard]] bool CanSkipPlayerGuiPassForRetainedVideo(bool* subtitleWork = nullptr) const override;
  bool IsLiveStream() const override;
  bool IsStreaming() const override;
  bool Supports(EINTERLACEMETHOD method) const override;
  EINTERLACEMETHOD GetDeinterlacingMethodDefault() const override;
  bool Supports(ESCALINGMETHOD method) const override;
  bool Supports(ERENDERFEATURE feature) const override;
  int GetActiveRenderMethod() const override;

  unsigned int RenderCaptureAlloc();
  void RenderCapture(unsigned int captureId, unsigned int width, unsigned int height,
                     int flags);
  void RenderCaptureRelease(unsigned int captureId);
  bool RenderCaptureGetPixels(unsigned int captureId, unsigned int millis, uint8_t* buffer,
                              unsigned int size);

  // IDispResource interface
  void OnLostDisplay() override;
  void OnResetDisplay() override;

  bool IsCaching() const override;
  int GetCacheLevel() const override;

  int OnDiscNavResult(void* pData, int iMessage) override;
  void GetVideoResolution(unsigned int &width, unsigned int &height) override;

  CVideoSettings GetVideoSettings() const override;
  KODI::VIDEO::VideoSettingsPlaybackState
  GetVideoSettingsPlaybackState() const override;
  KODI::VIDEO::VideoPresentationInfo GetVideoPresentationInfo() const override;
  void SetVideoSettings(CVideoSettings& settings) override;

  void SetUpdateStreamDetails();

protected:
  friend class CSelectionStreams;
  struct PlatformAuthorityInvalidationRegistration;

  // Keep platform signal routing in one callable production boundary so the
  // registered Wayland callback and deterministic tests exercise the same
  // authority handoff.
  static void DispatchOutputAuthorityInvalidation(
      CRenderManager& renderManager,
      const CWinSystemBase::OutputAuthorityInvalidationEvent& event);

  // Return the exact queue admission result; a running thread alone is not
  // proof that its replacement queue is still accepting messages.
  MsgQueueReturnCode QueuePlaybackReplacement(const CFileItem& file, const CPlayerOptions& options);

  // The initial owner-side start notification must precede worker preparation.
  void BeginInitialPlaybackPublication();
  void CompleteInitialPlaybackPublication(const CFileItem& file);
  // The outbound queue may execute after another request has replaced m_playerOptions.
  void QueuePlaybackStarted();
  void QueuePlaybackReady();
  void QueuePlaybackAVChange();
  void QueuePlaybackTerminal(bool close, bool error);
  void ReconcileInputStreamExitState(CFileItem& file);

  void OnStartup() override;
  void OnExit() override;
  void Process() override;
  void VideoParamsChange() override;
  void GetDebugInfo(std::string &audio, std::string &video, std::string &general) override;
  void UpdateClockSync(bool enabled) override;
  void UpdateRenderInfo(CRenderInfo &info) override;
  void UpdateRenderBuffers(int queued, int discard, int free) override;
  void UpdateGuiRender(bool gui) override;
  void UpdateVideoRender(bool video) override;

  virtual void CreatePlayers();
  void DestroyPlayers();

  void Prepare();
  bool ShouldDeferSync(bool ready, std::chrono::steady_clock::time_point now);
  bool OpenStream(CCurrentStream& current, int64_t demuxerId, int iStream, int source, bool reset = true);
  bool OpenAudioStream(CDVDStreamInfo& hint, bool reset = true);
  bool OpenVideoStream(CDVDStreamInfo& hint, bool reset = true);
  void PublishDisplayAdaptationEvidence(const CDVDStreamInfo* hint,
                                        bool itemBoundary,
                                        bool stopped = false,
                                        bool configured = false,
                                        std::optional<KODI::WINDOWING::VideoScanType> decodedScan =
                                            std::nullopt,
                                        std::optional<KODI::WINDOWING::VideoScanType> executionScan =
                                            std::nullopt,
                                        std::optional<KODI::WINDOWING::ExactPositiveRational>
                                            configuredPresentationCadence = std::nullopt);
  bool OpenSubtitleStream(const CDVDStreamInfo& hint);
  bool OpenTeletextStream(CDVDStreamInfo& hint);
  bool OpenRadioRDSStream(CDVDStreamInfo& hint);
  bool OpenAudioID3Stream(CDVDStreamInfo& hint);

  /** \brief Switches forced subtitles to forced subtitles matching the language of the current audio track.
  *          If these are not available, subtitles are disabled.
  */
  void AdaptForcedSubtitles();
  bool CloseStream(CCurrentStream& current, bool bWaitForBuffers);

  bool CheckIsCurrent(const CCurrentStream& current, CDemuxStream* stream, DemuxPacket* pkg);
  void ProcessPacket(CDemuxStream* pStream, DemuxPacket* pPacket);
  void ProcessAudioData(CDemuxStream* pStream, DemuxPacket* pPacket);
  void ProcessVideoData(CDemuxStream* pStream, DemuxPacket* pPacket);
  void ProcessSubData(CDemuxStream* pStream, DemuxPacket* pPacket);
  void ProcessTeletextData(CDemuxStream* pStream, DemuxPacket* pPacket);
  void ProcessRadioRDSData(CDemuxStream* pStream, DemuxPacket* pPacket);
  void ProcessAudioID3Data(CDemuxStream* pStream, DemuxPacket* pPacket);

  int  AddSubtitleFile(const std::string& filename, const std::string& subfilename = "");

  /*!
   * \brief Propagate enable stream callbacks to demuxers.
   * \param current The current stream
   * \param isEnabled Set to true to enable the stream, otherwise false
   */
  void SetEnableStream(CCurrentStream& current, bool isEnabled);

  bool KeepHiddenSubtitleStreamEnabled() const;

  void SetSubtitleVisibleInternal(bool bVisible);

  enum SubtitleChange
  {
    FLAG_STATUS_CHANGE = 0x0001,
    FLAG_STREAMINFO_CHANGE = 0x0002,
  };
  void NotifySubtitleUpdate(int flags);
  void NotifyAudioUpdate();
  void NotifyVideoUpdate();

  /**
   * one of the DVD_PLAYSPEED defines
   */
  void SetPlaySpeed(int iSpeed);

  enum ECacheState
  {
    CACHESTATE_DONE = 0,
    CACHESTATE_FULL,     // player is filling up the demux queue
    CACHESTATE_INIT,     // player is waiting for first packet of each stream
    CACHESTATE_PLAY,     // player is waiting for players to not be stalled
    CACHESTATE_FLUSH,    // temporary state player will choose startup between init or full
  };

  void SetCaching(ECacheState state);

  double GetQueueTime();
  CacheInfo GetCachingTimes();

  void FlushBuffers(
      double pts,
      bool accurate,
      bool sync,
      VideoFlushPolicy videoPolicy = VideoFlushPolicy::INVALIDATE,
      KODI::VIDEO::VideoLifecycleTransitionReason timelineReason =
          KODI::VIDEO::VideoLifecycleTransitionReason::FLUSH);

  void HandleMessages();
  // Independent control-thread observer for Phase-9 liveness. It has no
  // authority over renderer/output ownership and never performs recovery.
  void ObserveAsyncOperationLiveness();
  void HandlePlaySpeed();
  bool IsInMenuInternal() const;
  void SynchronizeDemuxer();
  void QueueAutoSceneSkip(std::chrono::milliseconds seekTime);
  void CheckAutoSceneSkip();
  bool CheckContinuity(CCurrentStream& current, DemuxPacket* pPacket);
  bool CheckSceneSkip(const CCurrentStream& current);
  std::chrono::milliseconds GetEdlTime(const CCurrentStream& current) const;
  std::chrono::milliseconds GetSourceStreamLength() const;
  bool CheckPlayerInit(CCurrentStream& current);
  void UpdateTimestamps(CCurrentStream& current, DemuxPacket* pPacket);
  IDVDStreamPlayer* GetStreamPlayer(unsigned int player);
  void SendPlayerMessage(std::shared_ptr<CDVDMsg> pMsg, unsigned int target);

  bool ReadPacket(DemuxPacket*& packet, CDemuxStream*& stream);
  bool IsValidStream(const CCurrentStream& stream);
  bool IsBetterStream(const CCurrentStream& current, CDemuxStream* stream);
  void CheckBetterStream(CCurrentStream& current, CDemuxStream* stream);
  void CheckStreamChanges(CCurrentStream& current, CDemuxStream* stream);

  bool OpenInputStream();
  bool OpenDemuxStream();
  void CloseDemuxer();
  void OpenDefaultStreams(bool reset = true);
  void UpdateHasVideoAudio();
  void PublishStreamPresence(std::atomic_bool& presence, bool present);

  void UpdatePlayState(double timeout);
  void PublishGuiPlayerState(SPlayerState state);
  void GetGeneralInfo(std::string& strVideoInfo);
  int64_t GetUpdatedTime();
  int64_t GetTime() const;
  float GetPercentage();

  virtual bool CanTempo();

  virtual void UpdateContent();
  void UpdateContentState();

  void UpdateFileItemStreamDetails(CFileItem& item, UpdateStreamDetails update);
  int GetPreviousChapter();
  std::optional<std::chrono::milliseconds> GetChapterPosMs(int chapterIdx = -1) const;
  // Translate a 1-based visible chapter number (as seen by GetChapter()/GetChapterCount())
  // to the 1-based chapter index expected by the demuxer/inputstream. Falls back to
  // returning visibleChapter unchanged if no mapping is available yet.
  int ToRawChapter(int visibleChapter) const;
  int GetPreviousBookmark(std::chrono::milliseconds ts);
  int GetNextBookmark(std::chrono::milliseconds ts);
  std::optional<std::chrono::milliseconds> GetBookmarkPos(int idx);

  struct SeekCandidate
  {
    int64_t targetTime;
    std::function<void()> action;
  };

  enum class SeekStep
  {
    NORMAL,
    LARGE,
  };

  static int64_t CalcTimeOrPercentSeekTarget(int64_t time,
                                             int64_t maxTime,
                                             Direction direction,
                                             SeekStep step);
  std::optional<SeekCandidate> GetTimeOrPercentSeekCandidate(int64_t time,
                                                             Direction direction,
                                                             SeekStep step);
  std::optional<SeekCandidate> GetChapterSeekCandidate(int64_t time, Direction direction);
  std::optional<SeekCandidate> GetBookmarkSeekCandidate(int64_t time, Direction direction);
  void ExecuteTimeSeek(int64_t target, Direction direction, bool accurate);
  bool EvaluateIsStreaming() const;

  bool m_players_created;

  CFileItem m_item;
  CPlayerOptions m_playerOptions;
  bool m_bAbortRequest;
  bool m_error;
  bool m_bCloseRequest;
  // CloseFile is also called from the destructor after the application-level
  // stop path. Remember successful terminal teardown so that this legitimate
  // repeated call cannot reset a still-pending canonical idle-output command.
  bool m_closeFinalized{false};
  bool m_rendererShutdownStarted{false};
  bool m_rendererShutdownComplete{false};

  ECacheState  m_caching;
  XbmcThreads::EndTime<> m_cachingTimer;

  std::unique_ptr<CProcessInfo> m_processInfo;

  CCurrentStream m_CurrentAudio;
  CCurrentStream m_CurrentVideo;
  CCurrentStream m_CurrentSubtitle;
  CCurrentStream m_CurrentTeletext;
  CCurrentStream m_CurrentRadioRDS;
  CCurrentStream m_CurrentAudioID3;

  CSelectionStreams m_SelectionStreams;
  std::vector<ProgramInfo> m_programs;

  struct SContent
  {
    mutable CCriticalSection m_section;
    CSelectionStreams m_selectionStreams;
    std::vector<ProgramInfo> m_programs;
    int m_videoIndex{-1};
    int m_audioIndex{-1};
    int m_subtitleIndex{-1};
  } m_content;

  int m_playSpeed;
  int m_streamPlayerSpeed;

  // TRICKPLAY_PAUSE_RECOVERY_20260902
  //
  // Returning directly from FF/RW to normal playback already performs a
  // synchronized trickplay recovery seek. An intervening pause used to erase
  // the immediately-previous trickplay speed before normal playback could
  // observe it. Preserve only the direction of that outstanding recovery
  // obligation across pause. A synchronous FlushBuffers() consumes it.
  std::optional<bool> m_pendingTrickplayRecoveryBackward;

  int m_demuxerSpeed = DVD_PLAYSPEED_NORMAL;
  struct SSpeedState
  {
    double lastpts{0.0}; // holds last display pts during ff/rw operations
    int64_t lasttime{0};
    double lastseekpts{0.0};
    double lastabstime{0.0};

    void Reset(double pts)
    {
      *this = {};
      if (pts != DVD_NOPTS_VALUE)
      {
        lastseekpts = pts;
      }
    }
  } m_SpeedState;

  struct TimelineNormalizer
  {
    void Reset(KODI::VIDEO::VideoLifecycleTransitionReason reason);
    void Apply(DemuxPacket* packet) const;
    void AddCorrection(DemuxPacket* packet, double correction);
    double ToSource(double timestamp) const;

    uint64_t Generation() const
    {
      return m_generation;
    }

    uint64_t NextGeneration() const
    {
      return m_generation + 1;
    }

  private:
    static void ApplyCorrection(DemuxPacket* packet, double correction);

    double m_offset{0.0};
    uint64_t m_generation{0};
  } m_timeline;

  uint64_t m_packetSequence{0};
  KODI::WINDOWING::PlaybackSessionIdentity m_displayAdaptationSession{};
  std::uint64_t m_displayAdaptationContentRevision{};
  std::optional<DecodedDisplayAdaptationEvidence> m_decodedDisplayAdaptationEvidence;

  CPlaybackOutputAdmission m_outputAdmission;

  CEvent m_initialPlaybackPublished{true, true};
  CDVDMessageQueue m_messenger;
  // Set by the audio/video message queues when their level can have fallen; the demux thread
  // waits on it instead of polling AcceptsData().
  CEvent m_demuxCapacityEvent;
  // Set by control changes the demux wait must observe that do not arrive through m_messenger:
  // close, and display loss/reset.
  CEvent m_demuxControlEvent;
  //! Wait for capacity, a control change, a player message, or the play-state publication due.
  void WaitForDemuxActivity();
  std::unique_ptr<CJobQueue> m_outboundEvents;

  std::unique_ptr<IDVDStreamPlayerVideo> m_VideoPlayerVideo;
  std::unique_ptr<IDVDStreamPlayerAudio> m_VideoPlayerAudio;
  std::unique_ptr<CVideoPlayerSubtitle> m_VideoPlayerSubtitle;
  std::unique_ptr<CDVDTeletextData> m_VideoPlayerTeletext;
  std::unique_ptr<CDVDRadioRDSData> m_VideoPlayerRadioRDS;
  std::unique_ptr<CVideoPlayerAudioID3> m_VideoPlayerAudioID3;

  CDVDClock m_clock;
  CDVDOverlayContainer m_overlayContainer;

  std::shared_ptr<CDVDInputStream> m_pInputStream;
  std::unique_ptr<CDVDDemux> m_pDemuxer;
  std::shared_ptr<CDVDDemux> m_pSubtitleDemuxer;
  std::unordered_map<int64_t, std::shared_ptr<CDVDDemux>> m_subtitleDemuxerMap;
  std::unique_ptr<CDVDDemuxCC> m_pCCDemuxer;

  CRenderManager m_renderManager;
  std::unordered_map<std::string, int> m_retirementLivenessEscalations;
  std::unordered_map<uint64_t, int> m_preparationLivenessEscalations;
  std::unique_ptr<PlatformAuthorityInvalidationRegistration>
      m_platformAuthorityInvalidationRegistration;

  struct SDVDInfo
  {
    void Clear()
    {
      state                =  DVDSTATE_NORMAL;
      iSelectedSPUStream   = -1;
      iSelectedAudioStream = -1;
      iSelectedVideoStream = -1;
      iDVDStillTime = std::chrono::milliseconds::zero();
      iDVDStillStartTime = {};
      syncClock = false;
    }

    int state;                // current dvdstate
    bool syncClock;
    std::chrono::milliseconds
        iDVDStillTime; // total time in ticks we should display the still before continuing
    std::chrono::time_point<std::chrono::steady_clock>
        iDVDStillStartTime; // time in ticks when we started the still
    int iSelectedSPUStream;   // mpeg stream id, or -1 if disabled
    int iSelectedAudioStream; // mpeg stream id, or -1 if disabled
    int iSelectedVideoStream; // mpeg stream id or angle, -1 if disabled
  } m_dvd;

  SPlayerState m_State;
  mutable CCriticalSection m_StateSection;
  XbmcThreads::EndTime<> m_syncTimer;

  std::optional<std::chrono::steady_clock::time_point> m_syncStartPtsWait;

  CEdl m_Edl;
  bool m_SkipCommercials;

  std::atomic_bool m_HasVideo{false};
  std::atomic_bool m_HasAudio{false};

  bool m_updateStreamDetails{false};

  std::atomic<bool> m_displayLost;

  double m_messageQueueTimeSize{0.0};
};
