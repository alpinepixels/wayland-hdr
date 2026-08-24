/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "ISerializable.h"
#include "cores/VideoPlayer/Interface/StreamInfo.h"
#include "utils/IArchivable.h"

#include <algorithm>
#include <array>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

class CStreamDetails;
class CVariant;
struct VideoStreamInfo;
struct AudioStreamInfo;
struct SubtitleStreamInfo;

class CStreamDetail : public IArchivable, public ISerializable
{
public:
  static constexpr int STREAM_DETAILS_VERSION = 3;
  static constexpr int STREAM_DETAILS_VERSION_FLAGS =
      3; // Version that introduced flags to audio and subtitle streams

  enum StreamType {
    VIDEO,
    AUDIO,
    SUBTITLE
  };

  // Source of the stream information
  // Order is important - higher values (towards end of list) take precedence over lower values
  // when updating stream details
  enum Source : uint8_t
  {
    UNDEFINED = 0,
    EXTERNAL = 10,
    MEDIA = 20,
    NFO = 30,
    LEGACY = 40
  };

  explicit CStreamDetail(StreamType type) : m_eType(type), m_pParent(nullptr) {}
  ~CStreamDetail() override = default;
  CStreamDetail(const CStreamDetail&) = default;
  CStreamDetail& operator=(const CStreamDetail&) = delete;
  virtual bool IsWorseThan(const CStreamDetail &that) const = 0;
  Source GetSource() const;
  void SetSource(Source source);
  int GetVersion() const { return m_version; }

  const StreamType m_eType;

protected:
  CStreamDetails *m_pParent;
  Source m_source{UNDEFINED};
  int m_version{STREAM_DETAILS_VERSION};
  friend class CStreamDetails;
  friend class CVideoDatabase;
};

class CStreamDetailVideo final : public CStreamDetail
{
public:
  CStreamDetailVideo();
  CStreamDetailVideo(const VideoStreamInfo& info, int duration, Source source);
  CStreamDetailVideo(const CStreamDetailVideo&) = default;
  CStreamDetailVideo& operator=(const CStreamDetailVideo& that);
  void Archive(CArchive& ar) override;
  void Serialize(CVariant& value) const override;
  bool IsWorseThan(const CStreamDetail &that) const override;

  int m_iWidth = 0;
  int m_iHeight = 0;
  float m_fAspect = 0.0;
  int m_iDuration = 0;
  std::string m_strCodec;
  std::string m_strStereoMode;
  std::string m_strLanguage;
  std::string m_strHdrType;
  std::string m_strHdrTypeAlt;
  std::string m_strHdrDetail;
};

class CStreamDetailAudio final : public CStreamDetail
{
public:
  CStreamDetailAudio();
  CStreamDetailAudio(const AudioStreamInfo& info, Source source);
  CStreamDetailAudio(const CStreamDetailAudio&) = default;
  void Archive(CArchive& ar) override;
  void Serialize(CVariant& value) const override;
  bool IsWorseThan(const CStreamDetail &that) const override;

  int m_iChannels = -1;
  std::string m_strCodec;
  std::string m_strLanguage;
  StreamFlags m_flags{StreamFlags::FLAG_NONE};
};

class CStreamDetailSubtitle final : public CStreamDetail
{
public:
  CStreamDetailSubtitle();
  CStreamDetailSubtitle(const SubtitleStreamInfo& info, Source source);
  CStreamDetailSubtitle(const CStreamDetailSubtitle&) = default;
  CStreamDetailSubtitle& operator=(const CStreamDetailSubtitle &that);
  void Archive(CArchive& ar) override;
  void Serialize(CVariant& value) const override;
  bool IsWorseThan(const CStreamDetail &that) const override;

  std::string m_strLanguage;
  StreamFlags m_flags{StreamFlags::FLAG_NONE};
};

class CStreamDetails final : public IArchivable, public ISerializable
{
public:
  CStreamDetails() { Reset(); }
  CStreamDetails(const CStreamDetails &that);
  CStreamDetails& operator=(const CStreamDetails &that);
  bool operator ==(const CStreamDetails &that) const;
  bool operator !=(const CStreamDetails &that) const;

  /*!
   * \brief A stream flag, and the name Kodi reads and writes for it in an NFO.
   */
  struct FlagName
  {
    StreamFlags flag;
    std::string_view name;
  };

  /*!
   * \brief The vocabulary of stream flag names used in NFOs.
   *
   * Written out in alphabetical order.
   */
  static constexpr auto STREAM_FLAG_NAMES = std::to_array<FlagName>({
      {StreamFlags::FLAG_COMMENT, "comment"},
      {StreamFlags::FLAG_DEFAULT, "default"},
      {StreamFlags::FLAG_DUB, "dub"},
      {StreamFlags::FLAG_FORCED, "forced"},
      {StreamFlags::FLAG_HEARING_IMPAIRED, "hearingimpaired"},
      {StreamFlags::FLAG_KARAOKE, "karaoke"},
      {StreamFlags::FLAG_LYRICS, "lyrics"},
      {StreamFlags::FLAG_ORIGINAL, "original"},
      {StreamFlags::FLAG_STILL_IMAGES, "stillimages"},
      {StreamFlags::FLAG_VISUAL_IMPAIRED, "visualimpaired"},
      {StreamFlags::FLAG_WEBVTT_DATA_PACKETS, "webvttdatapackets"},
  });

  static_assert(std::ranges::is_sorted(STREAM_FLAG_NAMES, {}, &FlagName::name),
                "STREAM_FLAG_NAMES must be in alphabetical order - StreamFlagsToNames() walks it "
                "in order and its callers rely on the names coming out sorted");

  static std::string VideoDimsToResolutionDescription(int iWidth, int iHeight);
  static std::string VideoAspectToAspectDescription(float fAspect);

  /*!
   * \brief Break a flag set out into its names, in alphabetical order.
   * \param flags The flags to name.
   * \return One entry per set bit that has a name; empty for FLAG_NONE.
   */
  static std::vector<std::string> StreamFlagsToNames(StreamFlags flags);

  /*!
   * \brief Look a single flag up by name.
   * \param name The name to look up. Leading and trailing space is ignored, as is case.
   * \return The matching flag, or FLAG_NONE if the name isn't known.
   */
  static StreamFlags StreamFlagFromName(std::string_view name);

  bool HasItems(void) const { return !m_vecItems.empty(); }
  int GetStreamCount(CStreamDetail::StreamType type) const;
  int GetVideoStreamCount(void) const;
  int GetAudioStreamCount(void) const;
  int GetSubtitleStreamCount(void) const;
  static std::string HdrTypeToString(StreamHdrType hdrType);
  const CStreamDetail* GetNthStream(CStreamDetail::StreamType type, int idx) const;

  std::string GetVideoCodec(int idx = 0) const;
  float GetVideoAspect(int idx = 0) const;
  int GetVideoWidth(int idx = 0) const;
  int GetVideoHeight(int idx = 0) const;
  std::string GetVideoHdrType(int idx = 0, bool alt = false) const;
  std::string GetVideoHdrDetail(int idx = 0) const;
  int GetVideoDuration(int idx = 0) const;
  void SetVideoDuration(int idx, const int duration);
  std::string GetStereoMode(int idx = 0) const;
  std::string GetVideoLanguage(int idx = 0) const;

  std::string GetAudioCodec(int idx = 0) const;
  std::string GetAudioLanguage(int idx = 0) const;
  int GetAudioChannels(int idx = 0) const;
  StreamFlags GetAudioFlags(int idx = 0) const;

  std::string GetSubtitleLanguage(int idx = 0) const;
  StreamFlags GetSubtitleFlags(int idx = 0) const;

  void AddStream(CStreamDetail *item);
  void Reset(void);
  void DetermineBestStreams(void);

  void Archive(CArchive& ar) override;
  void Serialize(CVariant& value) const override;

  bool SetStreams(const VideoStreamInfo& videoInfo,
                  int videoDuration,
                  const AudioStreamInfo& audioInfo,
                  const SubtitleStreamInfo& subtitleInfo,
                  CStreamDetail::Source source);

  CStreamDetail::Source GetSource(CStreamDetail::StreamType type, int idx) const;
  CStreamDetail::Source GetSources() const;
  void SetSources(CStreamDetail::Source source);
  bool ShouldUpdateWithNewDetails(const CStreamDetails& newInfo) const;

  int GetVersion(CStreamDetail::StreamType type, int idx) const;

private:
  CStreamDetail *NewStream(CStreamDetail::StreamType type);
  std::vector<std::unique_ptr<CStreamDetail>> m_vecItems;
  const CStreamDetailVideo *m_pBestVideo;
  const CStreamDetailAudio *m_pBestAudio;
  const CStreamDetailSubtitle *m_pBestSubtitle;
};
