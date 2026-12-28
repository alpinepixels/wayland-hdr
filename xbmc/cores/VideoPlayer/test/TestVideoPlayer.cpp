/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "GUIUserMessages.h"
#include "guilib/GUIMessage.h"
#include "guilib/StereoscopicsManager.h"
#include "jobs/JobQueue.h"
#include "ServiceBroker.h"
#include "application/AppInboundProtocol.h"
#include "application/Application.h"
#include "application/ApplicationSettingsHandling.h"
#include "application/ApplicationStackHelper.h"
#include "cores/IPlayerCallback.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "cores/VideoPlayer/DVDMessageQueue.h"
#include "cores/VideoPlayer/DVDDemuxers/DVDDemux.h"
#include "cores/VideoPlayer/DVDDemuxers/DVDDemuxFFmpeg.h"
#include "cores/VideoPlayer/DVDInputStreams/DVDInputStream.h"
#include "cores/VideoPlayer/Interface/InputStreamConstants.h"
#include "cores/VideoPlayer/VideoPlayer.h"
#include "jobs/JobManager.h"
#include "settings/Settings.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <optional>
#include <stdexcept>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace std::chrono_literals;

class CTestPlayerCallback : public IPlayerCallback
{
public:
  void OnPlayBackEnded() override {}
  void OnPlayBackStarted(const CFileItem& file) override
  {
    if (onStarted)
      onStarted(file);
  }
  std::function<void(const CFileItem&)> onStarted;
  void OnPlayBackStopped() override {}
  void OnPlayBackError() override {}
  void OnQueueNextItem() override {}

  void OnPlayBackBuffering(bool buffering) override
  {
    bufferingEvents.push_back(buffering);
  }

  std::vector<bool> bufferingEvents;
};

enum class TestSeekStep
{
  NORMAL,
  LARGE,
};

class CTestVideoPlayer : public CVideoPlayer
{
public:
  explicit CTestVideoPlayer(IPlayerCallback& c) : CVideoPlayer(c) {}
  virtual ~CTestVideoPlayer() {}

  bool InvokeShouldDeferSync(bool ready,
                             bool timestampPending,
                             double audioPts,
                             double videoPts,
                             std::chrono::steady_clock::time_point now)
  {
    m_CurrentAudio.starttime = audioPts;
    m_CurrentVideo.starttime = videoPts;
    m_CurrentVideo.starttimePending = timestampPending;
    return ShouldDeferSync(ready, now);
  }

  int InvokeGetPreviousBookmark(std::chrono::milliseconds ts) { return GetPreviousBookmark(ts); }
  int InvokeGetNextBookmark(std::chrono::milliseconds ts) { return GetNextBookmark(ts); }
  std::optional<std::chrono::milliseconds> InvokeGetBookmarkPos(int idx)
  {
    return GetBookmarkPos(idx);
  }
  bool InvokeEvaluateIsStreaming() const { return EvaluateIsStreaming(); }

  bool InvokeKeepHiddenSubtitleStreamEnabled() const { return KeepHiddenSubtitleStreamEnabled(); }
  void SetSelectedSubtitle(int id, int source, AVCodecID codec, int flags = 0)
  {
    m_CurrentSubtitle.id = id;
    m_CurrentSubtitle.source = source;
    m_CurrentSubtitle.hint.codec = codec;
    m_CurrentSubtitle.hint.flags = flags;
  }

  void EnterInitialBuffering() { SetCaching(CACHESTATE_INIT); }
  void EnterFullBuffering() { SetCaching(CACHESTATE_FULL); }
  void CompleteBuffering() { SetCaching(CACHESTATE_DONE); }

  bool ApplyQueuedPlaybackSpeed(int speed)
  {
    m_messenger.Init();

    const CDVDMsgPlayerSetSpeed::SpeedParams params{speed, false};

    const bool queued =
        m_messenger.Put(std::make_shared<CDVDMsgPlayerSetSpeed>(params)) == MSGQ_OK;

    if (queued)
      HandleMessages();

    m_messenger.End();

    return queued;
  }

  MsgQueueReturnCode QueueReplacement(const CFileItem& item, const CPlayerOptions& options)
  {
    return QueuePlaybackReplacement(item, options);
  }

  void InitReplacementQueue() { m_messenger.Init(); }
  void AbortReplacementQueue() { m_messenger.Abort(); }
  void EndReplacementQueue() { m_messenger.End(); }
  MsgQueueReturnCode TakeReplacement(std::shared_ptr<CDVDMsg>& message)
  {
    return m_messenger.Get(message, 0ms);
  }

  void BeginInitialStart() { BeginInitialPlaybackPublication(); }
  void CompleteInitialStart(const CFileItem& file) { CompleteInitialPlaybackPublication(file); }
  bool InitialStartPublished() { return m_initialPlaybackPublished.Signaled(); }
  void SetRequestIdentity(const PlaybackRequestIdentity& request)
  {
    m_playerOptions.requestIdentity = request;
  }
  void BlockOutbound(CEvent& release)
  {
    m_outboundEvents->Submit([&release]() { release.Wait(); });
  }
  void PublishQueuedStart() { QueuePlaybackStarted(); }
  void PublishQueuedReady() { QueuePlaybackReady(); }
  void PublishQueuedAVChange() { QueuePlaybackAVChange(); }
  void PublishQueuedTerminal(bool close, bool error) { QueuePlaybackTerminal(close, error); }
  bool DrainOutbound() { return m_outboundEvents->WaitForCompletion(5s); }
  bool StartupAborted() const { return m_bAbortRequest && m_error; }
  void SetExitTimes(double time, double total)
  {
    m_State.time = time;
    m_State.timeMax = total;
  }
  void ReconcileExit(CFileItem& item) { ReconcileInputStreamExitState(item); }
  double ExitTime() const { return m_State.time; }
  double ExitTotal() const { return m_State.timeMax; }

  bool IsCachingDone() const { return m_caching == CACHESTATE_DONE; }

  void SetCurrentVideoId(int id) { m_CurrentVideo.id = id; }
  void SetCurrentAudioId(int id) { m_CurrentAudio.id = id; }
  void SetHasVideo(bool hasVideo) { PublishStreamPresence(m_HasVideo, hasVideo); }
  void SetHasAudio(bool hasAudio) { PublishStreamPresence(m_HasAudio, hasAudio); }
  bool GetHasVideo() const { return m_HasVideo; }
  bool GetHasAudio() const { return m_HasAudio; }
  void InvokeUpdateHasVideoAudio() { UpdateHasVideoAudio(); }

  void SetItem(const CFileItem& item) { m_item = item; }
  void SetInputStream(std::shared_ptr<CDVDInputStream> inputStream)
  {
    m_pInputStream = inputStream;
  }
  void SetDemuxer(std::unique_ptr<CDVDDemux> demuxer) { m_pDemuxer = std::move(demuxer); }

  constexpr static SeekStep ConvertTestSeekStep(TestSeekStep step)
  {
    if (step == TestSeekStep::NORMAL)
      return SeekStep::NORMAL;
    else if (step == TestSeekStep::LARGE)
      return SeekStep::LARGE;
    throw std::out_of_range("missing mapping");
  }

  static int64_t InvokeCalcTimeOrPercentSeekTarget(int64_t time,
                                                   int64_t maxTime,
                                                   Direction direction,
                                                   TestSeekStep step)
  {
    return CalcTimeOrPercentSeekTarget(time, maxTime, direction, ConvertTestSeekStep(step));
  }
};

class TestVideoPlayer : public testing::Test
{
protected:
  static void SetUpTestSuite()
  {
    CServiceBroker::RegisterJobManager(std::make_shared<CJobManager>());
  }
  static void TearDownTestSuite()
  {
    // Workers retain a reference to their manager until they retire. Drain
    // them while the fixture still owns the registered manager.
    CServiceBroker::GetJobManager()->CancelJobs();
    CServiceBroker::UnregisterJobManager();
  }
};

TEST_F(TestVideoPlayer, ReplacementAdmissionRejectsUninitializedAbortedAndEndedQueue)
{
  CTestPlayerCallback callback;
  CTestVideoPlayer player(callback);
  const CFileItem item("/video/replacement.mkv", false);
  const CPlayerOptions options;

  EXPECT_EQ(player.QueueReplacement(item, options), MSGQ_NOT_INITIALIZED);
  player.InitReplacementQueue();
  player.AbortReplacementQueue();
  EXPECT_EQ(player.QueueReplacement(item, options), MSGQ_ABORT);
  player.EndReplacementQueue();
  EXPECT_EQ(player.QueueReplacement(item, options), MSGQ_NOT_INITIALIZED);
}

TEST_F(TestVideoPlayer, ReplacementAdmissionPreservesExactItemAndOptions)
{
  CTestPlayerCallback callback;
  CTestVideoPlayer player(callback);
  CFileItem item("/video/original.mkv", false);
  CPlayerOptions options;
  options.starttime = 42.0;
  player.InitReplacementQueue();
  ASSERT_EQ(player.QueueReplacement(item, options), MSGQ_OK);

  item.SetPath("/video/later.mkv");
  options.starttime = 99.0;
  std::shared_ptr<CDVDMsg> message;
  ASSERT_EQ(player.TakeReplacement(message), MSGQ_OK);
  ASSERT_TRUE(message);
  ASSERT_TRUE(message->IsType(CDVDMsg::PLAYER_OPENFILE));
  const auto replacement = std::static_pointer_cast<CDVDMsgOpenFile>(message);
  EXPECT_EQ(replacement->GetItem().GetPath(), "/video/original.mkv");
  EXPECT_DOUBLE_EQ(replacement->GetOptions().starttime, 42.0);
  EXPECT_EQ(player.TakeReplacement(message), MSGQ_TIMEOUT);
  player.EndReplacementQueue();
}

TEST_F(TestVideoPlayer, ReplacementAdmissionRetainsOriginatingCloseContext)
{
  CTestPlayerCallback callback;
  CTestVideoPlayer player(callback);
  CApplicationStackHelper helper;
  const CFileItem item("/video/same-path-replacement.mkv", false);
  CPlayerOptions a;
  a.closeContext = helper.CapturePlaybackCloseContext(item);
  CPlayerOptions b;
  b.closeContext = helper.CapturePlaybackCloseContext(item);
  ASSERT_TRUE(a.closeContext && b.closeContext);
  ASSERT_NE(a.closeContext, b.closeContext);
  const auto aIdentity{a.closeContext};
  const auto bIdentity{b.closeContext};
  player.InitReplacementQueue();
  ASSERT_EQ(player.QueueReplacement(item, a), MSGQ_OK);
  ASSERT_EQ(player.QueueReplacement(item, b), MSGQ_OK);
  a = {};
  b = {};
  helper.Clear();
  std::shared_ptr<CDVDMsg> message;
  ASSERT_EQ(player.TakeReplacement(message), MSGQ_OK);
  ASSERT_TRUE(message && message->IsType(CDVDMsg::PLAYER_OPENFILE));
  EXPECT_EQ(std::static_pointer_cast<CDVDMsgOpenFile>(message)->GetOptions().closeContext,
            aIdentity);
  ASSERT_EQ(player.TakeReplacement(message), MSGQ_OK);
  ASSERT_TRUE(message && message->IsType(CDVDMsg::PLAYER_OPENFILE));
  EXPECT_EQ(std::static_pointer_cast<CDVDMsgOpenFile>(message)->GetOptions().closeContext,
            bIdentity);
  player.EndReplacementQueue();
}

namespace
{
class CRequestRecordingCallback : public CTestPlayerCallback
{
public:
  struct Observation
  {
    std::string event;
    PlaybackRequestIdentity request;
    std::string path;
  };
  std::vector<Observation> observations;
  std::vector<PlaybackRequestIdentity> activations;
  void OnPlaybackRequestActivated(const PlaybackRequestIdentity& request) override
  {
    activations.push_back(request);
  }

  void OnPlayBackStartedForRequest(const CFileItem& file,
                                   const PlaybackRequestIdentity& request) override
  {
    observations.push_back({"started", request, file.GetPath()});
  }
  void OnAVStartedForRequest(const CFileItem& file,
                             const PlaybackRequestIdentity& request) override
  {
    observations.push_back({"ready", request, file.GetPath()});
  }
  void OnAVChangeForRequest(const PlaybackRequestIdentity& request) override
  {
    observations.push_back({"changed", request, {}});
  }
  void OnPlayBackStoppedForRequest(const PlaybackRequestIdentity& request) override
  {
    observations.push_back({"stopped", request, {}});
  }
  void OnPlayBackErrorForRequest(const PlaybackRequestIdentity& request) override
  {
    observations.push_back({"error", request, {}});
  }
  void OnPlayBackEndedForRequest(const PlaybackRequestIdentity& request) override
  {
    observations.push_back({"ended", request, {}});
  }
};
} // namespace

TEST_F(TestVideoPlayer, PlaybackRequestIdentitySurvivesSamePathReplacementQueue)
{
  CTestPlayerCallback callback;
  CTestVideoPlayer player(callback);
  const CFileItem file("/video/same-path.mkv", false);
  CPlayerOptions a, b;
  a.requestIdentity = std::make_shared<const CPlaybackRequestIdentity>();
  b.requestIdentity = std::make_shared<const CPlaybackRequestIdentity>();
  const auto first = a.requestIdentity;
  const auto second = b.requestIdentity;
  ASSERT_NE(first, second);
  player.InitReplacementQueue();
  ASSERT_EQ(MSGQ_OK, player.QueueReplacement(file, a));
  ASSERT_EQ(MSGQ_OK, player.QueueReplacement(file, b));
  a = {};
  b = {};
  std::shared_ptr<CDVDMsg> message;
  ASSERT_EQ(MSGQ_OK, player.TakeReplacement(message));
  EXPECT_EQ(first, std::static_pointer_cast<CDVDMsgOpenFile>(message)->GetOptions().requestIdentity);
  ASSERT_EQ(MSGQ_OK, player.TakeReplacement(message));
  EXPECT_EQ(second, std::static_pointer_cast<CDVDMsgOpenFile>(message)->GetOptions().requestIdentity);
  player.EndReplacementQueue();
}

TEST_F(TestVideoPlayer, InitialStartNotificationCarriesExactRequestIdentity)
{
  CRequestRecordingCallback callback;
  CTestVideoPlayer player(callback);
  const CFileItem file("/video/initial.mkv", false);
  const auto request = std::make_shared<const CPlaybackRequestIdentity>();
  player.SetRequestIdentity(request);
  player.BeginInitialStart();
  player.CompleteInitialStart(file);
  ASSERT_EQ(1u, callback.activations.size());
  EXPECT_EQ(request, callback.activations.front());
  ASSERT_EQ(1u, callback.observations.size());
  EXPECT_EQ("started", callback.observations[0].event);
  EXPECT_EQ(request, callback.observations[0].request);
  EXPECT_EQ(file.GetPath(), callback.observations[0].path);
  EXPECT_TRUE(player.InitialStartPublished());
  player.EndReplacementQueue();
}

TEST_F(TestVideoPlayer, DeferredLifecycleNotificationsRetainProducerAcrossReplacement)
{
  CEvent release{true, false};
  CRequestRecordingCallback callback;
  CTestVideoPlayer player(callback);
  const auto a = std::make_shared<const CPlaybackRequestIdentity>();
  const auto b = std::make_shared<const CPlaybackRequestIdentity>();
  player.SetItem(CFileItem("/video/a.mkv", false));
  player.SetRequestIdentity(a);
  player.BlockOutbound(release);
  player.PublishQueuedStart();
  player.PublishQueuedReady();
  player.PublishQueuedAVChange();
  player.PublishQueuedTerminal(false, true);
  player.SetItem(CFileItem("/video/b.mkv", false));
  player.SetRequestIdentity(b);
  player.PublishQueuedStart();
  player.PublishQueuedReady();
  player.PublishQueuedTerminal(true, false);
  player.PublishQueuedTerminal(false, false);
  release.Set();
  ASSERT_TRUE(player.DrainOutbound());
  ASSERT_EQ(8u, callback.observations.size());
  const std::vector<std::string> expected{"started", "ready", "changed", "error",
                                          "started", "ready", "stopped", "ended"};
  for (size_t i = 0; i < expected.size(); ++i)
  {
    EXPECT_EQ(expected[i], callback.observations[i].event) << i;
    EXPECT_EQ(i < 4 ? a : b, callback.observations[i].request) << i;
  }
  EXPECT_EQ("/video/a.mkv", callback.observations[0].path);
  EXPECT_EQ("/video/a.mkv", callback.observations[1].path);
  EXPECT_EQ("/video/b.mkv", callback.observations[4].path);
  EXPECT_EQ("/video/b.mkv", callback.observations[5].path);
}

TEST_F(TestVideoPlayer, PlaybackRequestIdentitySurvivesGuiMessageCopies)
{
  auto request = std::make_shared<const CPlaybackRequestIdentity>();
  const auto other = std::make_shared<const CPlaybackRequestIdentity>();
  const std::weak_ptr<const CPlaybackRequestIdentity> lifetime{request};
  auto item = std::make_shared<CFileItem>("/video/a.mkv", false);
  CGUIMessage original(GUI_MSG_PLAYBACK_STARTED, 0, 0, 0, 0, item);
  original.SetPlaybackRequestIdentity(request);
  CGUIMessage copy(original);
  CGUIMessage assigned(GUI_MSG_PLAYBACK_ENDED, 0, 0);
  assigned = original;
  original.SetPlaybackRequestIdentity(other);
  request.reset();
  ASSERT_FALSE(lifetime.expired());
  EXPECT_EQ(lifetime.lock(), copy.GetPlaybackRequestIdentity());
  EXPECT_EQ(lifetime.lock(), assigned.GetPlaybackRequestIdentity());
  EXPECT_EQ(item, copy.GetItem());
  EXPECT_EQ(other, original.GetPlaybackRequestIdentity());
  const CGUIMessage unrelated(GUI_MSG_PLAYBACK_ENDED, 0, 0);
  EXPECT_FALSE(unrelated.GetPlaybackRequestIdentity());
}

TEST_F(TestVideoPlayer, InitialStartPublicationQualifiesQueueBeforeReleasingWorker)
{
  CTestPlayerCallback callback;
  CTestVideoPlayer player(callback);
  const CFileItem item("/video/start.mkv", false);
  bool notified = false;
  player.BeginInitialStart();
  EXPECT_FALSE(player.InitialStartPublished());
  callback.onStarted = [&](const CFileItem& started)
  {
    notified = true;
    EXPECT_EQ(started.GetPath(), item.GetPath());
    EXPECT_FALSE(player.InitialStartPublished());
    EXPECT_EQ(player.QueueReplacement(item, CPlayerOptions{}), MSGQ_OK);
  };
  player.CompleteInitialStart(item);
  EXPECT_TRUE(notified);
  EXPECT_TRUE(player.InitialStartPublished());
  std::shared_ptr<CDVDMsg> message;
  EXPECT_EQ(player.TakeReplacement(message), MSGQ_OK);
  player.EndReplacementQueue();
}

TEST_F(TestVideoPlayer, InitialStartPublicationExceptionReleasesAbortedWorker)
{
  CTestPlayerCallback callback;
  CTestVideoPlayer player(callback);
  player.BeginInitialStart();
  callback.onStarted = [](const CFileItem&) { throw std::runtime_error("start notification"); };
  EXPECT_THROW(player.CompleteInitialStart(CFileItem("/video/start.mkv", false)),
               std::runtime_error);
  EXPECT_TRUE(player.InitialStartPublished());
  EXPECT_TRUE(player.StartupAborted());
  player.EndReplacementQueue();
}

TEST_F(TestVideoPlayer, ExitWithoutInputStreamClearsPreviousPlaybackTimes)
{
  CTestPlayerCallback callback;
  CTestVideoPlayer player(callback);
  CFileItem item("/video/failed.mkv", false);
  player.SetExitTimes(123000, 240000);
  player.ReconcileExit(item);
  EXPECT_EQ(player.ExitTime(), 0.0);
  EXPECT_EQ(player.ExitTotal(), 0.0);
}

TEST(TestVideoPlayerAudioOutputSettings, PassthroughContractChangesAreAudioOnly)
{
  EXPECT_EQ(ClassifyPlaybackSettingChange(CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGH),
            PlaybackSettingChangeAction::REEVALUATE_AUDIO_OUTPUT);
  EXPECT_EQ(ClassifyPlaybackSettingChange(CSettings::SETTING_AUDIOOUTPUT_CONFIG),
            PlaybackSettingChangeAction::REEVALUATE_AUDIO_OUTPUT);
  EXPECT_EQ(ClassifyPlaybackSettingChange(CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE),
            PlaybackSettingChangeAction::REEVALUATE_AUDIO_OUTPUT);
  EXPECT_EQ(ClassifyPlaybackSettingChange(CSettings::SETTING_AUDIOOUTPUT_AC3PASSTHROUGH),
            PlaybackSettingChangeAction::REEVALUATE_AUDIO_OUTPUT);
  EXPECT_EQ(ClassifyPlaybackSettingChange(CSettings::SETTING_AUDIOOUTPUT_EAC3PASSTHROUGH),
            PlaybackSettingChangeAction::REEVALUATE_AUDIO_OUTPUT);
  EXPECT_EQ(ClassifyPlaybackSettingChange(CSettings::SETTING_AUDIOOUTPUT_DTSPASSTHROUGH),
            PlaybackSettingChangeAction::REEVALUATE_AUDIO_OUTPUT);
  EXPECT_EQ(ClassifyPlaybackSettingChange(CSettings::SETTING_AUDIOOUTPUT_TRUEHDPASSTHROUGH),
            PlaybackSettingChangeAction::REEVALUATE_AUDIO_OUTPUT);
  EXPECT_EQ(ClassifyPlaybackSettingChange(CSettings::SETTING_AUDIOOUTPUT_DTSHDPASSTHROUGH),
            PlaybackSettingChangeAction::REEVALUATE_AUDIO_OUTPUT);
  EXPECT_EQ(ClassifyPlaybackSettingChange(CSettings::SETTING_AUDIOOUTPUT_DTSHDCOREFALLBACK),
            PlaybackSettingChangeAction::REEVALUATE_AUDIO_OUTPUT);
}

TEST(TestVideoPlayerAudioOutputSettings, VideoAndSeekSettingsDoNotUseAudioOnlyRoute)
{
  EXPECT_EQ(ClassifyPlaybackSettingChange(CSettings::SETTING_VIDEOPLAYER_USEDISPLAYASCLOCK),
            PlaybackSettingChangeAction::NONE);
}

TEST(TestVideoPlayerAudioOutputSettings, CapabilityMustBeCurrentForRequestedGeneration)
{
  EXPECT_FALSE(IsAERawCapabilityAuthoritative(
      {AERawCapabilityState::NON_CURRENT, 5}, 5));
  EXPECT_FALSE(IsAERawCapabilityAuthoritative(
      {AERawCapabilityState::CURRENT_UNSUPPORTED, 4}, 5));
  EXPECT_TRUE(IsAERawCapabilityAuthoritative(
      {AERawCapabilityState::CURRENT_UNSUPPORTED, 5}, 5));
  EXPECT_TRUE(IsAERawCapabilityAuthoritative(
      {AERawCapabilityState::CURRENT_SUPPORTED, 6}, 5));

  // A later request supersedes an otherwise current older publication.
  EXPECT_FALSE(IsAERawCapabilityAuthoritative(
      {AERawCapabilityState::CURRENT_SUPPORTED, 5}, 6));
  EXPECT_TRUE(IsAERawCapabilityAuthoritative(
      {AERawCapabilityState::CURRENT_UNSUPPORTED, 6}, 6));
}

TEST_F(TestVideoPlayer, GetPreviousBookmark)
{
  CTestPlayerCallback playercallback;
  CTestVideoPlayer player(playercallback);

  std::vector<std::chrono::milliseconds> bookmarks{100s, 200s};
  player.SetBookmarks(bookmarks);

  std::chrono::milliseconds ts{0s};
  int idx = player.InvokeGetPreviousBookmark(ts);
  EXPECT_EQ(-1, idx);
  ts = 100s;
  idx = player.InvokeGetPreviousBookmark(ts);
  EXPECT_EQ(-1, idx);
  // 5-second grade delay
  ts = 105s;
  idx = player.InvokeGetPreviousBookmark(ts);
  EXPECT_EQ(-1, idx);
  ts = 106s;
  idx = player.InvokeGetPreviousBookmark(ts);
  EXPECT_EQ(0, idx);
  ts = 200s;
  idx = player.InvokeGetPreviousBookmark(ts);
  EXPECT_EQ(0, idx);
  // 5-second grade delay
  ts = 205s;
  idx = player.InvokeGetPreviousBookmark(ts);
  EXPECT_EQ(0, idx);
  ts = 206s;
  idx = player.InvokeGetPreviousBookmark(ts);
  EXPECT_EQ(1, idx);
}

TEST_F(TestVideoPlayer, GetNextBookmark)
{
  CTestPlayerCallback playercallback;
  CTestVideoPlayer player(playercallback);

  std::vector<std::chrono::milliseconds> bookmarks{100s, 200s};
  player.SetBookmarks(bookmarks);

  std::chrono::milliseconds ts{0s};
  int idx = player.InvokeGetNextBookmark(ts);
  EXPECT_EQ(0, idx);
  ts = 100s;
  idx = player.InvokeGetNextBookmark(ts);
  EXPECT_EQ(1, idx);
  ts = 101s;
  idx = player.InvokeGetNextBookmark(ts);
  EXPECT_EQ(1, idx);
  ts = 200s;
  idx = player.InvokeGetNextBookmark(ts);
  EXPECT_EQ(-1, idx);
  ts = 201s;
  idx = player.InvokeGetNextBookmark(ts);
  EXPECT_EQ(-1, idx);
}

TEST_F(TestVideoPlayer, GetBookmarkPos)
{
  CTestPlayerCallback playercallback;
  CTestVideoPlayer player(playercallback);

  std::vector<std::chrono::milliseconds> bookmarks{100s, 200s};
  player.SetBookmarks(bookmarks);

  std::optional<std::chrono::milliseconds> pos = player.InvokeGetBookmarkPos(-1);

  EXPECT_FALSE(pos.has_value());

  pos = player.InvokeGetBookmarkPos(0);
  EXPECT_TRUE(pos.has_value());
  if (pos.has_value())
  {
    // braces to quiet clang warning
    EXPECT_EQ(100s, pos.value());
  }

  pos = player.InvokeGetBookmarkPos(1);
  EXPECT_TRUE(pos.has_value());
  if (pos.has_value())
  {
    // braces to quiet clang warning
    EXPECT_EQ(200s, pos.value());
  }

  pos = player.InvokeGetBookmarkPos(2);
  EXPECT_FALSE(pos.has_value());
}

TEST_F(TestVideoPlayer, UpdateHasVideoAudioClearsStaleVideoFlag)
{
  // simulates a mixed playlist transition from a music video to an audio-only
  // track: the previous item left m_HasVideo true, but the new item has no
  // video stream (m_CurrentVideo.id < 0), so the stale flag must be cleared
  CTestPlayerCallback playercallback;
  CTestVideoPlayer player(playercallback);

  player.SetHasVideo(true);
  player.SetHasAudio(true);
  player.SetCurrentVideoId(-1);
  player.SetCurrentAudioId(0);

  player.InvokeUpdateHasVideoAudio();

  EXPECT_FALSE(player.GetHasVideo());
  EXPECT_TRUE(player.GetHasAudio());
}

TEST_F(TestVideoPlayer, UpdateHasVideoAudioKeepsFlagsWhenStreamsOpen)
{
  CTestPlayerCallback playercallback;
  CTestVideoPlayer player(playercallback);

  player.SetHasVideo(true);
  player.SetHasAudio(true);
  player.SetCurrentVideoId(0);
  player.SetCurrentAudioId(0);

  player.InvokeUpdateHasVideoAudio();

  EXPECT_TRUE(player.GetHasVideo());
  EXPECT_TRUE(player.GetHasAudio());
}

TEST_F(TestVideoPlayer, CalcTimeOrPercentSeekTargetCompat)
{
  const std::shared_ptr<CAdvancedSettings> advancedSettings =
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  ASSERT_TRUE(advancedSettings != nullptr);

  // Back compatibility mode
  // time based jumps allowed
  advancedSettings->m_videoSmoothPercentToTimeSeeking = false;
  advancedSettings->m_videoUseTimeSeeking = true;

  // ensure video long enough to engage time jumps
  int64_t maxTime = 2000 * advancedSettings->m_videoTimeSeekForwardBig + 1000;

  EXPECT_EQ(advancedSettings->m_videoTimeSeekForwardBig * 1000,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::FORWARD,
                                                                TestSeekStep::LARGE));

  EXPECT_EQ(advancedSettings->m_videoTimeSeekForward * 1000,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::FORWARD,
                                                                TestSeekStep::NORMAL));

  EXPECT_EQ(advancedSettings->m_videoTimeSeekBackwardBig * 1000,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::BACKWARD,
                                                                TestSeekStep::LARGE));

  EXPECT_EQ(advancedSettings->m_videoTimeSeekBackward * 1000,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::BACKWARD,
                                                                TestSeekStep::NORMAL));

  // video not long enough => percent based jumps
  maxTime = 2000 * advancedSettings->m_videoTimeSeekForwardBig - 1000;

  EXPECT_EQ(maxTime * advancedSettings->m_videoPercentSeekForwardBig / 100,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::FORWARD,
                                                                TestSeekStep::LARGE));

  EXPECT_EQ(maxTime * advancedSettings->m_videoPercentSeekForward / 100,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::FORWARD,
                                                                TestSeekStep::NORMAL));

  EXPECT_EQ(maxTime * advancedSettings->m_videoPercentSeekBackwardBig / 100,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::BACKWARD,
                                                                TestSeekStep::LARGE));

  EXPECT_EQ(maxTime * advancedSettings->m_videoPercentSeekBackward / 100,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::BACKWARD,
                                                                TestSeekStep::NORMAL));
}

TEST_F(TestVideoPlayer, CalcTimeOrPercentSeekTargetPercent)
{
  const std::shared_ptr<CAdvancedSettings> advancedSettings =
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  ASSERT_TRUE(advancedSettings != nullptr);

  // Percent based only
  advancedSettings->m_videoSmoothPercentToTimeSeeking = false;
  advancedSettings->m_videoUseTimeSeeking = false;

  // duration that would have engaged time based jumps otherwise
  int64_t maxTime = 2000 * advancedSettings->m_videoTimeSeekForwardBig + 1000;

  EXPECT_EQ(maxTime * advancedSettings->m_videoPercentSeekForwardBig / 100,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::FORWARD,
                                                                TestSeekStep::LARGE));

  EXPECT_EQ(maxTime * advancedSettings->m_videoPercentSeekForward / 100,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::FORWARD,
                                                                TestSeekStep::NORMAL));

  EXPECT_EQ(maxTime * advancedSettings->m_videoPercentSeekBackwardBig / 100,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::BACKWARD,
                                                                TestSeekStep::LARGE));

  EXPECT_EQ(maxTime * advancedSettings->m_videoPercentSeekBackward / 100,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::BACKWARD,
                                                                TestSeekStep::NORMAL));
}

TEST_F(TestVideoPlayer, CalcTimeOrPercentSeekTargetSmooth)
{
  const std::shared_ptr<CAdvancedSettings> advancedSettings =
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  ASSERT_TRUE(advancedSettings != nullptr);

  // Smooth percent to time based jumps
  advancedSettings->m_videoSmoothPercentToTimeSeeking = true;

  // Tests pattern: find the threshold between percent-based and time-based using
  // the advanced settings, then try a maxTime under and over the threshold

  int64_t threshold = advancedSettings->m_videoTimeSeekForwardBig * 1000 * 100 /
                      advancedSettings->m_videoPercentSeekForwardBig;

  // percent based for small durations
  int64_t maxTime = threshold / 2;

  EXPECT_EQ(maxTime * advancedSettings->m_videoPercentSeekForwardBig / 100,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::FORWARD,
                                                                TestSeekStep::LARGE));
  // time based for large durations
  maxTime = threshold * 2;

  EXPECT_EQ(advancedSettings->m_videoTimeSeekForwardBig * 1000,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::FORWARD,
                                                                TestSeekStep::LARGE));

  // Repeat for the other types of jumps
  threshold = advancedSettings->m_videoTimeSeekForward * 1000 * 100 /
              advancedSettings->m_videoPercentSeekForward;

  maxTime = threshold / 2;

  EXPECT_EQ(maxTime * advancedSettings->m_videoPercentSeekForward / 100,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::FORWARD,
                                                                TestSeekStep::NORMAL));

  maxTime = threshold * 2;

  EXPECT_EQ(advancedSettings->m_videoTimeSeekForward * 1000,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::FORWARD,
                                                                TestSeekStep::NORMAL));

  threshold = advancedSettings->m_videoTimeSeekBackwardBig * 1000 * 100 /
              advancedSettings->m_videoPercentSeekBackwardBig;

  maxTime = threshold / 2;

  EXPECT_EQ(maxTime * advancedSettings->m_videoPercentSeekBackwardBig / 100,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::BACKWARD,
                                                                TestSeekStep::LARGE));

  maxTime = threshold * 2;

  EXPECT_EQ(advancedSettings->m_videoTimeSeekBackwardBig * 1000,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::BACKWARD,
                                                                TestSeekStep::LARGE));

  threshold = advancedSettings->m_videoTimeSeekBackward * 1000 * 100 /
              advancedSettings->m_videoPercentSeekBackward;

  maxTime = threshold / 2;

  EXPECT_EQ(maxTime * advancedSettings->m_videoPercentSeekBackward / 100,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::BACKWARD,
                                                                TestSeekStep::NORMAL));

  maxTime = threshold * 2;

  EXPECT_EQ(advancedSettings->m_videoTimeSeekBackward * 1000,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::BACKWARD,
                                                                TestSeekStep::NORMAL));
}

TEST_F(TestVideoPlayer, SyncWaitOnlyForPendingTimestamp)
{
  CTestPlayerCallback callback;
  CTestVideoPlayer player(callback);
  const std::chrono::steady_clock::time_point now{};
  EXPECT_FALSE(player.InvokeShouldDeferSync(true, false, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now));
  EXPECT_FALSE(player.InvokeShouldDeferSync(true, true, 1000000.0, DVD_NOPTS_VALUE, now));
  EXPECT_FALSE(player.InvokeShouldDeferSync(true, true, DVD_NOPTS_VALUE, 1000000.0, now));
  EXPECT_TRUE(player.InvokeShouldDeferSync(true, true, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now));
}

TEST_F(TestVideoPlayer, SyncWaitStartsWhenAnchorReady)
{
  CTestPlayerCallback callback;
  CTestVideoPlayer player(callback);
  const std::chrono::steady_clock::time_point now{};
  EXPECT_FALSE(player.InvokeShouldDeferSync(false, true, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now));
  EXPECT_TRUE(player.InvokeShouldDeferSync(true, true, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now + 5s));
  EXPECT_TRUE(
      player.InvokeShouldDeferSync(true, true, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now + 6999ms));
  EXPECT_FALSE(
      player.InvokeShouldDeferSync(true, true, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now + 7s));
  EXPECT_TRUE(
      player.InvokeShouldDeferSync(true, true, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now + 10s));
}

TEST_F(TestVideoPlayer, SyncWaitClearsWhenTimestampArrives)
{
  CTestPlayerCallback callback;
  CTestVideoPlayer player(callback);
  const std::chrono::steady_clock::time_point now{};
  EXPECT_TRUE(player.InvokeShouldDeferSync(true, true, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now));
  EXPECT_FALSE(player.InvokeShouldDeferSync(true, false, DVD_NOPTS_VALUE, 1000000.0, now + 1s));
  EXPECT_TRUE(player.InvokeShouldDeferSync(true, true, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now + 5s));
}

TEST_F(TestVideoPlayer, SyncWaitClearsWhenReadinessIsLost)
{
  CTestPlayerCallback callback;
  CTestVideoPlayer player(callback);
  const std::chrono::steady_clock::time_point now{};
  EXPECT_TRUE(player.InvokeShouldDeferSync(true, true, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now));
  EXPECT_FALSE(
      player.InvokeShouldDeferSync(false, true, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now + 1s));
  EXPECT_TRUE(player.InvokeShouldDeferSync(true, true, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now + 5s));
}

TEST_F(TestVideoPlayer, SyncWaitEndsForOrdinaryNoptsOutput)
{
  CTestPlayerCallback callback;
  CTestVideoPlayer player(callback);
  const std::chrono::steady_clock::time_point now{};
  EXPECT_TRUE(player.InvokeShouldDeferSync(true, true, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now));
  EXPECT_FALSE(
      player.InvokeShouldDeferSync(true, false, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now + 1s));
  EXPECT_TRUE(player.InvokeShouldDeferSync(true, true, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now + 5s));
}

namespace
{
class CTestInputStream : public CDVDInputStream
{
public:
  CTestInputStream(DVDStreamType type, const CFileItem& item, int64_t length = 0)
    : CDVDInputStream(type, item), m_length(length)
  {
  }
  int Read(uint8_t* buf, int buf_size) override { return 0; }
  int64_t Seek(int64_t offset, int whence) override { return 0; }
  int64_t GetLength() override { return m_length; }
  bool IsEOF() override { return false; }

private:
  int64_t m_length;
};

class CTestDemux : public CDVDDemux
{
public:
  explicit CTestDemux(bool streaming = false) : m_isStreaming(streaming) {}
  bool Reset() override { return true; }
  void Flush() override {}
  void Abort() override {}
  DemuxPacket* Read() override { return nullptr; }
  bool SeekTime(double time, bool backwards = false, double* startpts = nullptr) override
  {
    return true;
  }
  CDemuxStream* GetStream(int iStreamId) const override { return nullptr; }
  std::vector<CDemuxStream*> GetStreams() const override { return {}; }
  int GetNrOfStreams() const override { return 0; }
  bool IsStreaming() const override { return m_isStreaming; }

private:
  bool m_isStreaming{false};
};
} // namespace

TEST_F(TestVideoPlayer, SpeedCommandPublishesBufferingExit)
{
  CTestPlayerCallback callback;
  CTestVideoPlayer player(callback);

  const CFileItem item("/home/user/video.mkv", false);
  player.SetInputStream(
      std::make_shared<CTestInputStream>(DVDSTREAM_TYPE_FILE, item));

  // Reproduce the startup sequence: normal playback speed is
  // requested while the player is still in initial buffering.
  player.EnterInitialBuffering();

  ASSERT_EQ(callback.bufferingEvents, (std::vector<bool>{true}));

  ASSERT_TRUE(player.ApplyQueuedPlaybackSpeed(DVD_PLAYSPEED_NORMAL));
  EXPECT_TRUE(player.IsCachingDone());

  EXPECT_EQ(callback.bufferingEvents, (std::vector<bool>{true, false}));

  // Repeated commands outside buffering must not publish another exit.
  callback.bufferingEvents.clear();

  ASSERT_TRUE(player.ApplyQueuedPlaybackSpeed(DVD_PLAYSPEED_NORMAL));
  EXPECT_TRUE(callback.bufferingEvents.empty());

  // The full-cache state must obey the same lifecycle contract.
  player.EnterFullBuffering();

  ASSERT_EQ(callback.bufferingEvents, (std::vector<bool>{true}));

  ASSERT_TRUE(player.ApplyQueuedPlaybackSpeed(DVD_PLAYSPEED_NORMAL));
  EXPECT_TRUE(player.IsCachingDone());

  EXPECT_EQ(callback.bufferingEvents, (std::vector<bool>{true, false}));

  // A pause command can also terminate caching. The independent
  // playback pause callback remains responsible for paused activity.
  callback.bufferingEvents.clear();

  player.EnterInitialBuffering();

  ASSERT_EQ(callback.bufferingEvents, (std::vector<bool>{true}));

  ASSERT_TRUE(player.ApplyQueuedPlaybackSpeed(DVD_PLAYSPEED_PAUSE));
  EXPECT_TRUE(player.IsCachingDone());

  EXPECT_EQ(callback.bufferingEvents, (std::vector<bool>{true, false}));

  // Resume outside buffering does not produce a duplicate notification.
  callback.bufferingEvents.clear();

  ASSERT_TRUE(player.ApplyQueuedPlaybackSpeed(DVD_PLAYSPEED_NORMAL));
  EXPECT_TRUE(callback.bufferingEvents.empty());

  // Preserve the ordinary buffering-completion path.
  player.EnterInitialBuffering();
  player.CompleteBuffering();

  EXPECT_EQ(callback.bufferingEvents, (std::vector<bool>{true, false}));
}

TEST_F(TestVideoPlayer, HiddenSubtitlePacketRetentionIsRestrictedToSelectedFileText)
{
  CTestPlayerCallback callback;
  CTestVideoPlayer player(callback);
  const CFileItem item("/home/user/video.mkv", false);
  player.SetItem(item);
  player.SetInputStream(std::make_shared<CTestInputStream>(DVDSTREAM_TYPE_FILE, item, 1000));
  player.SetDemuxer(std::make_unique<CDVDDemuxFFmpeg>());

  EXPECT_FALSE(player.InvokeKeepHiddenSubtitleStreamEnabled());
  player.SetSelectedSubtitle(8, STREAM_SOURCE_DEMUX, AV_CODEC_ID_SUBRIP);
  EXPECT_TRUE(player.InvokeKeepHiddenSubtitleStreamEnabled());
  player.SetSelectedSubtitle(8, STREAM_SOURCE_DEMUX, AV_CODEC_ID_TEXT);
  EXPECT_TRUE(player.InvokeKeepHiddenSubtitleStreamEnabled());
  player.SetSelectedSubtitle(8, STREAM_SOURCE_DEMUX, AV_CODEC_ID_SUBRIP, StreamFlags::FLAG_FORCED);
  EXPECT_FALSE(player.InvokeKeepHiddenSubtitleStreamEnabled());
  for (const auto codec : {AV_CODEC_ID_ASS, AV_CODEC_ID_HDMV_PGS_SUBTITLE, AV_CODEC_ID_DVD_SUBTITLE})
  {
    player.SetSelectedSubtitle(8, STREAM_SOURCE_DEMUX, codec);
    EXPECT_FALSE(player.InvokeKeepHiddenSubtitleStreamEnabled());
  }
  player.SetSelectedSubtitle(8, STREAM_SOURCE_DEMUX_SUB, AV_CODEC_ID_SUBRIP);
  EXPECT_FALSE(player.InvokeKeepHiddenSubtitleStreamEnabled());
  player.SetSelectedSubtitle(8, STREAM_SOURCE_DEMUX, AV_CODEC_ID_SUBRIP);
  player.SetInputStream(std::make_shared<CTestInputStream>(DVDSTREAM_TYPE_FILE, item));
  EXPECT_FALSE(player.InvokeKeepHiddenSubtitleStreamEnabled());
  player.SetInputStream(std::make_shared<CTestInputStream>(DVDSTREAM_TYPE_ADDON, item, 1000));
  EXPECT_FALSE(player.InvokeKeepHiddenSubtitleStreamEnabled());
  player.SetInputStream(std::make_shared<CTestInputStream>(DVDSTREAM_TYPE_FILE, item, 1000));
  player.SetDemuxer(std::make_unique<CTestDemux>(true));
  EXPECT_FALSE(player.InvokeKeepHiddenSubtitleStreamEnabled());
  player.SetDemuxer(std::make_unique<CTestDemux>(false));
  EXPECT_FALSE(player.InvokeKeepHiddenSubtitleStreamEnabled());
}

TEST_F(TestVideoPlayer, IsStreamingLocalFileReturnsFalse)
{
  CTestPlayerCallback playercallback;
  CTestVideoPlayer player(playercallback);

  // Local files
  player.SetItem(CFileItem("C:\\Videos\\movie.mkv", false));
  EXPECT_FALSE(player.InvokeEvaluateIsStreaming());

  player.SetItem(CFileItem("/home/user/video.mp4", false));
  EXPECT_FALSE(player.InvokeEvaluateIsStreaming());

  // Network shares
  player.SetItem(CFileItem("smb://192.168.1.1/movies/video.mkv", false));
  EXPECT_FALSE(player.InvokeEvaluateIsStreaming());

  // Direct HTTP file playback
  player.SetItem(CFileItem("http://example.com/video.mp4", false));
  EXPECT_FALSE(player.InvokeEvaluateIsStreaming());
}

TEST_F(TestVideoPlayer, IsStreamingManifestExtensionsReturnsTrue)
{
  CTestPlayerCallback playercallback;
  CTestVideoPlayer player(playercallback);

  player.SetItem(CFileItem("http://example.com/playlist.m3u8", false));
  EXPECT_TRUE(player.InvokeEvaluateIsStreaming());

  player.SetItem(CFileItem("https://example.com/manifest.ism", false));
  EXPECT_TRUE(player.InvokeEvaluateIsStreaming());

  player.SetItem(CFileItem("https://example.com/path1/path2.ism/manifest?query=foo", false));
  EXPECT_TRUE(player.InvokeEvaluateIsStreaming());

  player.SetItem(CFileItem("http://example.com/PLAYLIST.MPD", false));
  EXPECT_TRUE(player.InvokeEvaluateIsStreaming());
}

TEST_F(TestVideoPlayer, IsStreamingMimeTypesReturnsTrue)
{
  CTestPlayerCallback playercallback;
  CTestVideoPlayer player(playercallback);

  CFileItem itemHls("http://example.com/stream", false);
  itemHls.SetMimeType("application/vnd.apple.mpegurl");
  player.SetItem(itemHls);
  EXPECT_TRUE(player.InvokeEvaluateIsStreaming());

  CFileItem itemDash("http://example.com/stream", false);
  itemDash.SetMimeType("application/dash+xml");
  player.SetItem(itemDash);
  EXPECT_TRUE(player.InvokeEvaluateIsStreaming());

  itemDash.SetMimeType("APPLICATION/DASH+XML");
  player.SetItem(itemDash);
  EXPECT_TRUE(player.InvokeEvaluateIsStreaming());
}

TEST_F(TestVideoPlayer, IsStreamingItemPropertiesReturnsTrue)
{
  CTestPlayerCallback playercallback;
  CTestVideoPlayer player(playercallback);

  CFileItem itemAddon("http://example.com/stream", false);
  itemAddon.SetProperty(STREAM_PROPERTY_INPUTSTREAM, "inputstream.adaptive");
  player.SetItem(itemAddon);
  EXPECT_TRUE(player.InvokeEvaluateIsStreaming());
}

TEST_F(TestVideoPlayer, IsStreamingInputStreamTypes)
{
  CTestPlayerCallback playercallback;
  CTestVideoPlayer player(playercallback);
  CFileItem item("http://example.com/generic", false);
  player.SetItem(item);

  //! @todo should partially move into InputStream unit tests and leave the test of IsStreaming here

  // File inputstream -> false
  player.SetInputStream(std::make_shared<CTestInputStream>(DVDSTREAM_TYPE_FILE, item));
  EXPECT_FALSE(player.InvokeEvaluateIsStreaming());

  // Addon inputstream (ex. inputstream.adaptive)
  player.SetInputStream(std::make_shared<CTestInputStream>(DVDSTREAM_TYPE_ADDON, item));
  EXPECT_TRUE(player.InvokeEvaluateIsStreaming());

  // FFmpeg inputstream
  player.SetInputStream(std::make_shared<CTestInputStream>(DVDSTREAM_TYPE_FFMPEG, item));
  EXPECT_TRUE(player.InvokeEvaluateIsStreaming());
}

TEST_F(TestVideoPlayer, IsStreamingDemuxerReturnsTrue)
{
  CTestPlayerCallback playercallback;
  CTestVideoPlayer player(playercallback);
  CFileItem item("http://example.com/generic", false);
  player.SetItem(item);

  player.SetDemuxer(std::make_unique<CTestDemux>(false));
  EXPECT_FALSE(player.InvokeEvaluateIsStreaming());

  player.SetDemuxer(std::make_unique<CTestDemux>(true));
  EXPECT_TRUE(player.InvokeEvaluateIsStreaming());
}

TEST_F(TestVideoPlayer, StreamPresencePublishesEffectiveChanges)
{
  CTestPlayerCallback callback;
  CTestVideoPlayer player(callback);
  struct ScopedPort
  {
    std::shared_ptr<CAppInboundProtocol> previous{CServiceBroker::GetAppPort()};
    std::shared_ptr<CAppInboundProtocol> current{std::make_shared<CAppInboundProtocol>(g_application)};
    ScopedPort() { CServiceBroker::RegisterAppPort(current); }
    ~ScopedPort()
    {
      CServiceBroker::RegisterAppPort(std::move(previous));
      current->Close();
    }
  } port;
  auto& work = port.current->WorkAvailable();
  auto generation = work.SnapshotGuiWork();
  player.SetHasVideo(false);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  player.SetHasVideo(true);
  EXPECT_TRUE(player.HasVideo());
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  player.SetHasVideo(true);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  player.SetHasAudio(true);
  EXPECT_TRUE(player.HasAudio());
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  player.SetCurrentVideoId(-1);
  player.SetCurrentAudioId(0);
  player.InvokeUpdateHasVideoAudio();
  EXPECT_FALSE(player.HasVideo());
  EXPECT_TRUE(player.HasAudio());
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  player.InvokeUpdateHasVideoAudio();
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
}


TEST_F(TestVideoPlayer, NotificationActivationPrecedesDelayedStartDelivery)
{
  CEvent release{true, false};
  CRequestRecordingCallback callback;
  CTestVideoPlayer player(callback);
  const auto a = std::make_shared<const CPlaybackRequestIdentity>();
  const auto b = std::make_shared<const CPlaybackRequestIdentity>();
  player.SetItem(CFileItem("/video/same-path.mkv", false));
  player.BlockOutbound(release);
  player.SetRequestIdentity(a);
  player.PublishQueuedStart();
  player.SetRequestIdentity(b);
  player.PublishQueuedStart();
  const auto activatedBeforeRelease = callback.activations;
  release.Set();
  ASSERT_TRUE(player.DrainOutbound());
  EXPECT_EQ((std::vector<PlaybackRequestIdentity>{a, b}), activatedBeforeRelease);
  ASSERT_EQ(2u, callback.observations.size());
  EXPECT_EQ(a, callback.observations[0].request);
  EXPECT_EQ(b, callback.observations[1].request);
}


TEST_F(TestVideoPlayer, PriorityQueueWaitPreservesDeadlineDuringOrdinaryTraffic)
{
  CDVDMessageQueue queue("priority deadline test");
  queue.Init();
  const auto message = std::make_shared<CDVDMsgPlayerSetSpeed>(
      CDVDMsgPlayerSetSpeed::SpeedParams{DVD_PLAYSPEED_NORMAL, false});
  CEvent producerReady(true);
  std::atomic_bool producerFailed{false};
  std::atomic_bool naturalEnd{false};
  std::jthread producer([&](std::stop_token stop)
  {
    const auto end = std::chrono::steady_clock::now() + 900ms;
    while (!stop.stop_requested() && std::chrono::steady_clock::now() < end)
    {
      if (queue.Put(message, 0) != MSGQ_OK)
        producerFailed = true;
      producerReady.Set();
      std::this_thread::sleep_for(3ms);
    }
    if (!stop.stop_requested())
      naturalEnd = true;
  });
  ASSERT_TRUE(producerReady.Wait(2s));
  const auto start = std::chrono::steady_clock::now();
  std::shared_ptr<CDVDMsg> received;
  int priority = 1;
  const auto result = queue.Get(received, 100ms, priority);
  const auto elapsed = std::chrono::steady_clock::now() - start;
  const bool trafficEndedBeforeReturn = naturalEnd.load();
  producer.request_stop();
  producer.join();

  EXPECT_FALSE(producerFailed.load());
  EXPECT_EQ(MSGQ_TIMEOUT, result);
  EXPECT_EQ(nullptr, received);
  EXPECT_EQ(1, priority);
  // A generous upper bound leaves scheduling headroom. The old implementation
  // extends its wait until the 900 ms producer stops and then waits another 100 ms.
  EXPECT_FALSE(trafficEndedBeforeReturn) << "ineligible traffic renewed the wait budget";
  EXPECT_LT(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count(), 600)
      << "priority-only wait exceeded its original deadline";
  priority = 0;
  EXPECT_EQ(MSGQ_OK, queue.Get(received, 0ms, priority));
  EXPECT_EQ(message, received);
}

TEST_F(TestVideoPlayer, QueueDeadlinePreservesPriorityAndNonblockingReads)
{
  CDVDMessageQueue queue("priority control test");
  queue.Init();
  const auto ordinary = std::make_shared<CDVDMsgPlayerSetSpeed>(
      CDVDMsgPlayerSetSpeed::SpeedParams{DVD_PLAYSPEED_NORMAL, false});
  const auto control = std::make_shared<CDVDMsgPlayerSetSpeed>(
      CDVDMsgPlayerSetSpeed::SpeedParams{DVD_PLAYSPEED_PAUSE, false});
  ASSERT_EQ(MSGQ_OK, queue.Put(ordinary, 0));
  std::shared_ptr<CDVDMsg> received;
  int priority = 1;
  EXPECT_EQ(MSGQ_TIMEOUT, queue.Get(received, 0ms, priority));
  EXPECT_EQ(nullptr, received);
  ASSERT_EQ(MSGQ_OK, queue.Put(control, 1));
  EXPECT_EQ(MSGQ_OK, queue.Get(received, 0ms, priority));
  EXPECT_EQ(control, received);
  priority = 0;
  EXPECT_EQ(MSGQ_OK, queue.Get(received, 0ms, priority));
  EXPECT_EQ(ordinary, received);
}

TEST_F(TestVideoPlayer, QueueDeadlinePreservesAbortDuringPriorityWait)
{
  CDVDMessageQueue queue("priority abort test");
  queue.Init();
  const auto ordinary = std::make_shared<CDVDMsgPlayerSetSpeed>(
      CDVDMsgPlayerSetSpeed::SpeedParams{DVD_PLAYSPEED_NORMAL, false});
  ASSERT_EQ(MSGQ_OK, queue.Put(ordinary, 0));
  std::jthread aborter([&]()
  {
    std::this_thread::sleep_for(10ms);
    queue.Abort();
  });
  std::shared_ptr<CDVDMsg> received;
  int priority = 1;
  EXPECT_EQ(MSGQ_ABORT, queue.Get(received, 2s, priority));
  EXPECT_EQ(nullptr, received);
}

TEST(TestStereoPlaybackInteraction, StopDuringChoiceDoesNotApplyOrResume)
{
  bool current = true;
  int pauses = 0;
  int applies = 0;
  int resumes = 0;
  KODI::GUILIB::RunStereoPlaybackInteraction(
      [&] { return current; }, [&] { ++pauses; return true; },
      [&] { current = false; return std::optional<int>{1}; },
      [&](int) { ++applies; }, [&] { ++resumes; });
  EXPECT_EQ(1, pauses);
  EXPECT_EQ(0, applies);
  EXPECT_EQ(0, resumes);
}

TEST(TestStereoPlaybackInteraction, SamePlayerReplacementInvalidatesChoice)
{
  auto player = std::make_shared<int>(0);
  const auto a = std::make_shared<const CPlaybackRequestIdentity>();
  const auto b = std::make_shared<const CPlaybackRequestIdentity>();
  const KODI::GUILIB::StereoPlaybackIdentity original{a, player};
  auto active = original;
  int applies = 0;
  int resumes = 0;
  KODI::GUILIB::RunStereoPlaybackInteraction(
      [&] { return original.Matches(active); }, [] { return true; },
      [&] { active.request = b; return std::optional<int>{1}; },
      [&](int) { ++applies; }, [&] { ++resumes; });
  EXPECT_EQ(0, applies);
  EXPECT_EQ(0, resumes);
  EXPECT_FALSE(original.Matches(active));
}

TEST(TestStereoPlaybackInteraction, DoesNotOwnPlayerAndRejectsDifferentLegacyPlayer)
{
  auto player = std::make_shared<int>(0);
  auto replacement = std::make_shared<int>(0);
  const KODI::GUILIB::StereoPlaybackIdentity old{{}, player};
  const KODI::GUILIB::StereoPlaybackIdentity next{{}, replacement};
  EXPECT_FALSE(old.Matches(next));
  player.reset();
  EXPECT_TRUE(old.player.expired());
}

TEST(TestStereoPlaybackInteraction, StaleAdmissionDoesNotInvokeAnyOperation)
{
  int calls = 0;
  KODI::GUILIB::RunStereoPlaybackInteraction(
      [] { return false; }, [&] { ++calls; return true; },
      [&] { ++calls; return std::optional<int>{1}; },
      [&](int) { ++calls; }, [&] { ++calls; });
  EXPECT_EQ(0, calls);
}

TEST(TestStereoPlaybackInteraction, PreservesExistingPauseAndAppliesConfirmedChoice)
{
  int selected = 0;
  int resumes = 0;
  KODI::GUILIB::RunStereoPlaybackInteraction(
      [] { return true; }, [] { return false; }, [] { return std::optional<int>{7}; },
      [&](int value) { selected = value; }, [&] { ++resumes; });
  EXPECT_EQ(7, selected);
  EXPECT_EQ(0, resumes);
}

TEST(TestStereoPlaybackInteraction, CancellationRestoresOnlyOwnedPause)
{
  int applies = 0;
  int resumes = 0;
  KODI::GUILIB::RunStereoPlaybackInteraction(
      [] { return true; }, [] { return true; }, [] { return std::optional<int>{}; },
      [&](int) { ++applies; }, [&] { ++resumes; });
  EXPECT_EQ(0, applies);
  EXPECT_EQ(1, resumes);
}

TEST(TestStereoPlaybackInteraction, RetirementDuringApplyPreventsResume)
{
  bool current = true;
  int resumes = 0;
  KODI::GUILIB::RunStereoPlaybackInteraction(
      [&] { return current; }, [] { return true; }, [] { return std::optional<int>{1}; },
      [&](int) { current = false; }, [&] { ++resumes; });
  EXPECT_EQ(0, resumes);
}

TEST(TestStereoPlaybackInteraction, NativeAdmissionWaitsForStreamsReady)
{
  auto player = std::make_shared<int>(0);
  const auto request = std::make_shared<const CPlaybackRequestIdentity>();
  const KODI::GUILIB::StereoPlaybackIdentity identity{request, player};
  KODI::GUILIB::StereoStreamChangeAdmission admission;
  const auto current = [&](const auto& value) { return identity.Matches(value); };
  admission.Observe(identity, false);
  EXPECT_FALSE(admission.TakeReady(current));
  admission.Observe(identity, true);
  ASSERT_TRUE(admission.TakeReady(current));
  EXPECT_FALSE(admission.TakeReady(current));
  admission.Observe(identity, false);
  EXPECT_TRUE(admission.TakeReady(current));
}

TEST(TestStereoPlaybackInteraction, ReadyFromOldRequestCannotAdmitReplacement)
{
  auto player = std::make_shared<int>(0);
  const auto a = std::make_shared<const CPlaybackRequestIdentity>();
  const auto b = std::make_shared<const CPlaybackRequestIdentity>();
  const KODI::GUILIB::StereoPlaybackIdentity old{a, player};
  const KODI::GUILIB::StereoPlaybackIdentity next{b, player};
  KODI::GUILIB::StereoStreamChangeAdmission admission;
  admission.Observe(old, true);
  admission.Observe(next, false);
  const auto current = [&](const auto& value) { return next.Matches(value); };
  EXPECT_FALSE(admission.TakeReady(current));
  admission.Observe(next, true);
  EXPECT_TRUE(admission.TakeReady(current));
  admission.Reset();
  admission.Observe(next, false);
  EXPECT_FALSE(admission.TakeReady(current));
}

TEST(TestStereoPlaybackInteraction, RetiredPendingRequestIsDiscarded)
{
  auto player = std::make_shared<int>(0);
  const auto request = std::make_shared<const CPlaybackRequestIdentity>();
  const KODI::GUILIB::StereoPlaybackIdentity identity{request, player};
  KODI::GUILIB::StereoStreamChangeAdmission admission;
  admission.Observe(identity, true);
  EXPECT_FALSE(admission.TakeReady([](const auto&) { return false; }));
  EXPECT_FALSE(admission.TakeReady([](const auto&) { return true; }));
}
