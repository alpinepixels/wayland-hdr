/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "InfoTagVideo.h"

#include "AddonUtils.h"
#include "FileItem.h"
#include "ListItem.h"
#include "ServiceBroker.h"
#include "interfaces/legacy/Exception.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/LangCodeExpander.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include <optional>
#include <utility>

namespace XBMCAddon
{
  namespace xbmc
  {
    Actor::Actor(const String& name /* = emptyString */,
                 const String& role /* = emptyString */,
                 int order /* = -1 */,
                 const String& thumbnail /* = emptyString */)
      : m_name(name), m_role(role), m_order(order), m_thumbnail(thumbnail)
    {
      if (m_name.empty())
        throw WrongTypeException("Actor: name property must not be empty");
    }

    SActorInfo Actor::ToActorInfo() const
    {
      SActorInfo actorInfo;
      actorInfo.strName = m_name;
      actorInfo.strRole = m_role;
      actorInfo.order = m_order;
      actorInfo.thumbUrl = CScraperUrl(m_thumbnail);
      if (!actorInfo.thumbUrl.GetFirstThumbUrl().empty())
        actorInfo.thumb = CScraperUrl::GetThumbUrl(actorInfo.thumbUrl.GetFirstUrlByType());

      return actorInfo;
    }

    VideoStreamDetail::VideoStreamDetail(int width /* = 0 */,
                                         int height /* = 0 */,
                                         float aspect /* = 0.0f */,
                                         int duration /* = 0 */,
                                         const String& codec /* = emptyString */,
                                         const String& stereoMode /* = emptyString */,
                                         const String& language /* = emptyString */,
                                         const String& hdrType /* = emptyString */,
                                         const String& hdrDetail /* = emptyString */)
      : m_width(width),
        m_height(height),
        m_aspect(aspect),
        m_duration(duration),
        m_codec(codec),
        m_stereoMode(stereoMode),
        m_language(language),
        m_hdrType(hdrType),
        m_hdrDetail(hdrDetail)
    {
    }

    CStreamDetailVideo* VideoStreamDetail::ToStreamDetailVideo() const
    {
      auto streamDetail = new CStreamDetailVideo();
      streamDetail->m_iWidth = m_width;
      streamDetail->m_iHeight = m_height;
      streamDetail->m_fAspect = m_aspect;
      streamDetail->m_iDuration = m_duration;
      streamDetail->m_strCodec = m_codec;
      streamDetail->m_strStereoMode = m_stereoMode;
      streamDetail->m_strLanguage = CLangCodeExpander::AsISO6392B(m_language);
      streamDetail->m_strHdrType = m_hdrType;
      streamDetail->m_strHdrDetail = m_hdrDetail;

      return streamDetail;
    }

    AudioStreamDetail::AudioStreamDetail(int channels /* = -1 */,
                                         const String& codec /* = emptyString */,
                                         const String& language /* = emptyString */)
      : m_channels(channels), m_codec(codec), m_language(language)
    {
    }

    CStreamDetailAudio* AudioStreamDetail::ToStreamDetailAudio() const
    {
      auto streamDetail = new CStreamDetailAudio();
      streamDetail->m_iChannels = m_channels;
      streamDetail->m_strCodec = m_codec;
      streamDetail->m_strLanguage = CLangCodeExpander::AsISO6392B(m_language);

      return streamDetail;
    }

    SubtitleStreamDetail::SubtitleStreamDetail(const String& language /* = emptyString */)
      : m_language(language)
    {
    }

    CStreamDetailSubtitle* SubtitleStreamDetail::ToStreamDetailSubtitle() const
    {
      auto streamDetail = new CStreamDetailSubtitle();
      streamDetail->m_strLanguage = CLangCodeExpander::AsISO6392B(m_language);

      return streamDetail;
    }

    class InfoTagVideo::Access
    {
    public:
      Access(const InfoTagVideo& owner,
             bool local,
             bool legacyLock,
             std::source_location publisher = std::source_location::current())
      {
        if (owner.m_preparation)
          m_privateLock = owner.m_preparation->Acquire(local);
        if (!m_privateLock.owns_lock() && (owner.m_item || legacyLock))
          m_guiLock.emplace(owner.languageHook, owner.offscreen,
                            XBMCAddonUtils::GuiLockAccess::MAY_MUTATE, publisher);

        // Resolve within the admitted boundary. CFileItem assignment can delete
        // or replace its video tag even while the CFileItem itself survives.
        m_tag = owner.m_item ? owner.m_item->GetVideoInfoTag() : owner.infoTag;
      }

      CVideoInfoTag* Get() const { return m_tag; }

    private:
      std::unique_lock<std::mutex> m_privateLock;
      std::optional<XBMCAddonUtils::GuiLock> m_guiLock;
      CVideoInfoTag* m_tag{nullptr};
    };

    InfoTagVideo::InfoTagVideo(std::shared_ptr<CFileItem> item,
                               std::shared_ptr<ListItemPreparation> preparation,
                               bool offscreen)
      : infoTag(nullptr),
        offscreen(offscreen),
        owned(false),
        m_item(std::move(item)),
        m_preparation(std::move(preparation))
    {
    }

    InfoTagVideo::InfoTagVideo(bool offscreen /* = false */)
      : infoTag(new CVideoInfoTag), offscreen(offscreen), owned(true)
    {
    }

    InfoTagVideo::InfoTagVideo(const CVideoInfoTag* tag)
      : infoTag(new CVideoInfoTag(*tag)), offscreen(true), owned(true)
    {
    }

    InfoTagVideo::InfoTagVideo(CVideoInfoTag* tag, bool offscreen /* = false */)
      : infoTag(tag), offscreen(offscreen), owned(false)
    {
    }

    InfoTagVideo::~InfoTagVideo()
    {
      if (owned)
        delete infoTag;
    }

    int InfoTagVideo::getDbId()
    {
      Access lock(*this, true, false);
      return lock.Get()->m_iDbId;
    }

    String InfoTagVideo::getDirector()
    {
      Access lock(*this, false, false);
      return StringUtils::Join(lock.Get()->m_director, CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoItemSeparator);
    }

    std::vector<String> InfoTagVideo::getDirectors()
    {
      Access lock(*this, true, false);
      return lock.Get()->m_director;
    }

    String InfoTagVideo::getWritingCredits()
    {
      Access lock(*this, false, false);
      return StringUtils::Join(lock.Get()->m_writingCredits, CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoItemSeparator);
    }

    std::vector<String> InfoTagVideo::getWriters()
    {
      Access lock(*this, true, false);
      return lock.Get()->m_writingCredits;
    }

    String InfoTagVideo::getGenre()
    {
      Access lock(*this, false, false);
      return StringUtils::Join(lock.Get()->m_genre, CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoItemSeparator);
    }

    std::vector<String> InfoTagVideo::getGenres()
    {
      Access lock(*this, true, false);
      return lock.Get()->m_genre;
    }

    String InfoTagVideo::getTagLine()
    {
      Access lock(*this, true, false);
      return lock.Get()->m_strTagLine;
    }

    String InfoTagVideo::getPlotOutline()
    {
      Access lock(*this, true, false);
      return lock.Get()->m_strPlotOutline;
    }

    String InfoTagVideo::getPlot()
    {
      Access lock(*this, true, false);
      return lock.Get()->m_strPlot;
    }

    String InfoTagVideo::getPictureURL()
    {
      Access lock(*this, false, true);
      lock.Get()->m_strPictureURL.Parse();
      return lock.Get()->m_strPictureURL.GetFirstThumbUrl();
    }

    String InfoTagVideo::getTVShowTitle()
    {
      Access lock(*this, true, false);
      return lock.Get()->m_strShowTitle;
    }

    String InfoTagVideo::getTitle()
    {
      Access lock(*this, true, false);
      return lock.Get()->m_strTitle;
    }

    String InfoTagVideo::getMediaType()
    {
      Access lock(*this, true, false);
      return lock.Get()->m_type;
    }

    String InfoTagVideo::getVotes()
    {
      CLog::Log(
          LOGWARNING,
          "InfoTagVideo.getVotes() is deprecated and might be removed in future Kodi versions. "
          "Please use InfoTagVideo.getVotesAsInt().");

      return std::to_string(getVotesAsInt());
    }

    int InfoTagVideo::getVotesAsInt(const String& type /* = "" */)
    {
      Access lock(*this, true, false);
      return lock.Get()->GetRating(type).votes;
    }

    String InfoTagVideo::getCast()
    {
      Access lock(*this, false, false);
      return lock.Get()->GetCast("\n", true);
    }

    std::vector<Actor*> InfoTagVideo::getActors()
    {
      Access lock(*this, false, false);
      std::vector<Actor*> actors;
      actors.reserve(lock.Get()->m_cast.size());

      for (const auto& cast : lock.Get()->m_cast)
        actors.push_back(new Actor(cast.strName, cast.strRole, cast.order, cast.thumbUrl.GetFirstUrlByType().m_url));

      return actors;
    }

    String InfoTagVideo::getFile()
    {
      Access lock(*this, true, false);
      return lock.Get()->m_strFile;
    }

    String InfoTagVideo::getPath()
    {
      Access lock(*this, true, false);
      return lock.Get()->m_strPath;
    }

    String InfoTagVideo::getFilenameAndPath()
    {
      Access lock(*this, true, false);
      return lock.Get()->m_strFileNameAndPath;
    }

    String InfoTagVideo::getIMDBNumber()
    {
      Access lock(*this, true, false);
      return lock.Get()->GetUniqueID();
    }

    int InfoTagVideo::getSeason()
    {
      Access lock(*this, true, false);
      return lock.Get()->m_iSeason;
    }

    int InfoTagVideo::getEpisode()
    {
      Access lock(*this, true, false);
      return lock.Get()->m_iEpisode;
    }

    int InfoTagVideo::getYear()
    {
      Access lock(*this, true, false);
      return lock.Get()->GetYear();
    }

    double InfoTagVideo::getRating(const String& type /* = "" */)
    {
      Access lock(*this, true, false);
      return static_cast<double>(lock.Get()->GetRating(type).rating);
    }

    int InfoTagVideo::getUserRating()
    {
      Access lock(*this, true, false);
      return lock.Get()->m_iUserRating;
    }

    int InfoTagVideo::getPlayCount()
    {
      Access lock(*this, true, false);
      return lock.Get()->GetPlayCount();
    }

    String InfoTagVideo::getLastPlayed()
    {
      CLog::Log(LOGWARNING, "InfoTagVideo.getLastPlayed() is deprecated and might be removed in "
                            "future Kodi versions. Please use InfoTagVideo.getLastPlayedAsW3C().");

      Access lock(*this, false, false);
      return lock.Get()->m_lastPlayed.GetAsLocalizedDateTime();
    }

    String InfoTagVideo::getLastPlayedAsW3C()
    {
      Access lock(*this, false, false);
      return lock.Get()->m_lastPlayed.GetAsW3CDateTime();
    }

    String InfoTagVideo::getOriginalTitle()
    {
      Access lock(*this, true, false);
      return lock.Get()->m_strOriginalTitle;
    }

    String InfoTagVideo::getOriginalLanguage()
    {
      Access lock(*this, true, false);
      return lock.Get()->GetOriginalLanguage();
    }

    String InfoTagVideo::getPremiered()
    {
      CLog::Log(LOGWARNING, "InfoTagVideo.getPremiered() is deprecated and might be removed in "
                            "future Kodi versions. Please use InfoTagVideo.getPremieredAsW3C().");

      Access lock(*this, false, false);
      return lock.Get()->GetPremiered().GetAsLocalizedDate();
    }

    String InfoTagVideo::getPremieredAsW3C()
    {
      Access lock(*this, true, false);
      return lock.Get()->GetPremiered().GetAsW3CDate();
    }

    String InfoTagVideo::getFirstAired()
    {
      CLog::Log(LOGWARNING, "InfoTagVideo.getFirstAired() is deprecated and might be removed in "
                            "future Kodi versions. Please use InfoTagVideo.getFirstAiredAsW3C().");

      Access lock(*this, false, false);
      return lock.Get()->m_firstAired.GetAsLocalizedDate();
    }

    String InfoTagVideo::getFirstAiredAsW3C()
    {
      Access lock(*this, true, false);
      return lock.Get()->m_firstAired.GetAsW3CDate();
    }

    String InfoTagVideo::getTrailer()
    {
      Access lock(*this, true, false);
      return lock.Get()->m_strTrailer;
    }

    std::vector<std::string> InfoTagVideo::getArtist()
    {
      Access lock(*this, true, false);
      return lock.Get()->m_artist;
    }

    String InfoTagVideo::getAlbum()
    {
      Access lock(*this, true, false);
      return lock.Get()->m_strAlbum;
    }

    int InfoTagVideo::getTrack()
    {
      Access lock(*this, true, false);
      return lock.Get()->m_iTrack;
    }

    unsigned int InfoTagVideo::getDuration()
    {
      Access lock(*this, true, false);
      return lock.Get()->GetDuration();
    }

    double InfoTagVideo::getResumeTime()
    {
      Access lock(*this, true, false);
      return lock.Get()->GetResumePoint().timeInSeconds;
    }

    double InfoTagVideo::getResumeTimeTotal()
    {
      Access lock(*this, true, false);
      return lock.Get()->GetResumePoint().totalTimeInSeconds;
    }

    String InfoTagVideo::getUniqueID(const char* key)
    {
      Access lock(*this, true, false);
      return lock.Get()->GetUniqueID(key);
    }

    void InfoTagVideo::setUniqueID(const String& uniqueID,
                                   const String& type /* = "" */,
                                   bool isDefault /* = false */)
    {
      Access lock(*this, true, true);
      setUniqueIDRaw(lock.Get(), uniqueID, type, isDefault);
    }

    void InfoTagVideo::setUniqueIDs(const std::map<String, String, std::less<>>& uniqueIDs,
                                    const String& defaultUniqueID /* = "" */)
    {
      Access lock(*this, true, true);
      setUniqueIDsRaw(lock.Get(), uniqueIDs, defaultUniqueID);
    }

    void InfoTagVideo::setDbId(int dbId)
    {
      Access lock(*this, true, true);
      setDbIdRaw(lock.Get(), dbId);
    }

    void InfoTagVideo::setYear(int year)
    {
      Access lock(*this, true, true);
      setYearRaw(lock.Get(), year);
    }

    void InfoTagVideo::setEpisode(int episode)
    {
      Access lock(*this, true, true);
      setEpisodeRaw(lock.Get(), episode);
    }

    void InfoTagVideo::setSeason(int season)
    {
      Access lock(*this, true, true);
      setSeasonRaw(lock.Get(), season);
    }

    void InfoTagVideo::setSortEpisode(int sortEpisode)
    {
      Access lock(*this, true, true);
      setSortEpisodeRaw(lock.Get(), sortEpisode);
    }

    void InfoTagVideo::setSortSeason(int sortSeason)
    {
      Access lock(*this, true, true);
      setSortSeasonRaw(lock.Get(), sortSeason);
    }

    void InfoTagVideo::setEpisodeGuide(const String& episodeGuide)
    {
      Access lock(*this, true, true);
      setEpisodeGuideRaw(lock.Get(), episodeGuide);
    }

    void InfoTagVideo::setTop250(int top250)
    {
      Access lock(*this, true, true);
      setTop250Raw(lock.Get(), top250);
    }

    void InfoTagVideo::setSetId(int setId)
    {
      Access lock(*this, true, true);
      setSetIdRaw(lock.Get(), setId);
    }

    void InfoTagVideo::setTrackNumber(int trackNumber)
    {
      Access lock(*this, true, true);
      setTrackNumberRaw(lock.Get(), trackNumber);
    }

    void InfoTagVideo::setRating(float rating,
                                 int votes /* = 0 */,
                                 const String& type /* = "" */,
                                 bool isDefault /* = false */)
    {
      Access lock(*this, true, true);
      setRatingRaw(lock.Get(), rating, votes, type, isDefault);
    }

    void InfoTagVideo::setRatings(const std::map<String, Tuple<float, int>>& ratings,
                                  const String& defaultRating /* = "" */)
    {
      Access lock(*this, true, true);
      setRatingsRaw(lock.Get(), ratings, defaultRating);
    }

    void InfoTagVideo::setUserRating(int userRating)
    {
      Access lock(*this, true, true);
      setUserRatingRaw(lock.Get(), userRating);
    }

    void InfoTagVideo::setPlaycount(int playcount)
    {
      Access lock(*this, true, true);
      setPlaycountRaw(lock.Get(), playcount);
    }

    void InfoTagVideo::setMpaa(const String& mpaa)
    {
      Access lock(*this, true, true);
      setMpaaRaw(lock.Get(), mpaa);
    }

    void InfoTagVideo::setPlot(const String& plot)
    {
      Access lock(*this, true, true);
      setPlotRaw(lock.Get(), plot);
    }

    void InfoTagVideo::setPlotOutline(const String& plotOutline)
    {
      Access lock(*this, true, true);
      setPlotOutlineRaw(lock.Get(), plotOutline);
    }

    void InfoTagVideo::setTitle(const String& title)
    {
      Access lock(*this, true, true);
      setTitleRaw(lock.Get(), title);
    }

    void InfoTagVideo::setOriginalTitle(const String& originalTitle)
    {
      Access lock(*this, true, true);
      setOriginalTitleRaw(lock.Get(), originalTitle);
    }

    bool InfoTagVideo::setOriginalLanguage(const String& language)
    {
      Access lock(*this, false, true);
      return setOriginalLanguageRaw(lock.Get(), language);
    }

    void InfoTagVideo::setSortTitle(const String& sortTitle)
    {
      Access lock(*this, true, true);
      setSortTitleRaw(lock.Get(), sortTitle);
    }

    void InfoTagVideo::setTagLine(const String& tagLine)
    {
      Access lock(*this, true, true);
      setTagLineRaw(lock.Get(), tagLine);
    }

    void InfoTagVideo::setTvShowTitle(const String& tvshowTitle)
    {
      Access lock(*this, true, true);
      setTvShowTitleRaw(lock.Get(), tvshowTitle);
    }

    void InfoTagVideo::setTvShowStatus(const String& tvshowStatus)
    {
      Access lock(*this, true, true);
      setTvShowStatusRaw(lock.Get(), tvshowStatus);
    }

    void InfoTagVideo::setGenres(std::vector<String> genre)
    {
      Access lock(*this, true, true);
      setGenresRaw(lock.Get(), std::move(genre));
    }

    void InfoTagVideo::setCountries(std::vector<String> countries)
    {
      Access lock(*this, true, true);
      setCountriesRaw(lock.Get(), std::move(countries));
    }

    void InfoTagVideo::setDirectors(std::vector<String> directors)
    {
      Access lock(*this, true, true);
      setDirectorsRaw(lock.Get(), std::move(directors));
    }

    void InfoTagVideo::setStudios(std::vector<String> studios)
    {
      Access lock(*this, true, true);
      setStudiosRaw(lock.Get(), std::move(studios));
    }

    void InfoTagVideo::setWriters(std::vector<String> writers)
    {
      Access lock(*this, true, true);
      setWritersRaw(lock.Get(), std::move(writers));
    }

    void InfoTagVideo::setDuration(int duration)
    {
      Access lock(*this, true, true);
      setDurationRaw(lock.Get(), duration);
    }

    void InfoTagVideo::setPremiered(const String& premiered)
    {
      Access lock(*this, true, true);
      setPremieredRaw(lock.Get(), premiered);
    }

    void InfoTagVideo::setSet(const String& set)
    {
      Access lock(*this, true, true);
      setSetRaw(lock.Get(), set);
    }

    void InfoTagVideo::setSetOverview(const String& setOverview)
    {
      Access lock(*this, true, true);
      setSetOverviewRaw(lock.Get(), setOverview);
    }

    void InfoTagVideo::setTags(std::vector<String> tags)
    {
      Access lock(*this, true, true);
      setTagsRaw(lock.Get(), std::move(tags));
    }

    void InfoTagVideo::setVideoAssetTitle(const String& videoAssetTitle)
    {
      Access lock(*this, true, false);
      setVideoAssetTitleRaw(lock.Get(), videoAssetTitle);
    }

    void InfoTagVideo::setProductionCode(const String& productionCode)
    {
      Access lock(*this, true, true);
      setProductionCodeRaw(lock.Get(), productionCode);
    }

    void InfoTagVideo::setFirstAired(const String& firstAired)
    {
      Access lock(*this, true, true);
      setFirstAiredRaw(lock.Get(), firstAired);
    }

    void InfoTagVideo::setLastPlayed(const String& lastPlayed)
    {
      Access lock(*this, true, true);
      setLastPlayedRaw(lock.Get(), lastPlayed);
    }

    void InfoTagVideo::setAlbum(const String& album)
    {
      Access lock(*this, true, true);
      setAlbumRaw(lock.Get(), album);
    }

    void InfoTagVideo::setVotes(int votes)
    {
      Access lock(*this, true, true);
      setVotesRaw(lock.Get(), votes);
    }

    void InfoTagVideo::setTrailer(const String& trailer)
    {
      Access lock(*this, true, true);
      setTrailerRaw(lock.Get(), trailer);
    }

    void InfoTagVideo::setPath(const String& path)
    {
      Access lock(*this, true, true);
      setPathRaw(lock.Get(), path);
    }

    void InfoTagVideo::setFilenameAndPath(const String& filenameAndPath)
    {
      Access lock(*this, true, true);
      setFilenameAndPathRaw(lock.Get(), filenameAndPath);
    }

    void InfoTagVideo::setIMDBNumber(const String& imdbNumber)
    {
      Access lock(*this, true, true);
      setIMDBNumberRaw(lock.Get(), imdbNumber);
    }

    void InfoTagVideo::setDateAdded(const String& dateAdded)
    {
      Access lock(*this, true, true);
      setDateAddedRaw(lock.Get(), dateAdded);
    }

    void InfoTagVideo::setMediaType(const String& mediaType)
    {
      Access lock(*this, true, false);
      setMediaTypeRaw(lock.Get(), mediaType);
    }

    void InfoTagVideo::setShowLinks(std::vector<String> showLinks)
    {
      Access lock(*this, true, true);
      setShowLinksRaw(lock.Get(), std::move(showLinks));
    }

    void InfoTagVideo::setArtists(std::vector<String> artists)
    {
      Access lock(*this, true, true);
      setArtistsRaw(lock.Get(), std::move(artists));
    }

    void InfoTagVideo::setCast(const std::vector<const Actor*>& actors)
    {
      std::vector<SActorInfo> cast;
      cast.reserve(actors.size());
      for (const auto& actor : actors)
        cast.push_back(actor->ToActorInfo());

      {
        Access lock(*this, true, true);
        setCastRaw(lock.Get(), std::move(cast));
      }
    }

    void InfoTagVideo::setResumePoint(double time, double totalTime /* = 0.0 */)
    {
      Access lock(*this, true, true);
      setResumePointRaw(lock.Get(), time, totalTime);
    }

    void InfoTagVideo::addSeason(int number,
                                 std::string name /* = "" */,
                                 std::string plot /* = "" */)
    {
      Access lock(*this, true, true);
      addSeasonRaw(lock.Get(), number, std::move(name), std::move(plot));
    }

    void InfoTagVideo::addSeasons(const std::vector<Tuple<int, std::string, std::string>>& seasons)
    {
      Access lock(*this, true, true);
      addSeasonsRaw(lock.Get(), seasons);
    }

    void InfoTagVideo::addVideoStream(const VideoStreamDetail* stream)
    {
      if (stream == nullptr)
        return;

      auto streamDetail = stream->ToStreamDetailVideo();
      {
        Access lock(*this, false, true);
        addStreamRaw(lock.Get(), streamDetail);
        finalizeStreamsRaw(lock.Get());
      }
    }

    void InfoTagVideo::addAudioStream(const AudioStreamDetail* stream)
    {
      if (stream == nullptr)
        return;

      auto streamDetail = stream->ToStreamDetailAudio();
      {
        Access lock(*this, false, true);
        addStreamRaw(lock.Get(), streamDetail);
        finalizeStreamsRaw(lock.Get());
      }
    }

    void InfoTagVideo::addSubtitleStream(const SubtitleStreamDetail* stream)
    {
      if (stream == nullptr)
        return;

      auto streamDetail = stream->ToStreamDetailSubtitle();
      {
        Access lock(*this, false, true);
        addStreamRaw(lock.Get(), streamDetail);
        finalizeStreamsRaw(lock.Get());
      }
    }

    void InfoTagVideo::addAvailableArtwork(const std::string& url,
                                           const std::string& art_type,
                                           const std::string& preview,
                                           const std::string& referrer,
                                           const std::string& cache,
                                           bool post,
                                           bool isgz,
                                           int season)
    {
      Access lock(*this, false, true);
      addAvailableArtworkRaw(lock.Get(), url, art_type, preview, referrer, cache, post, isgz, season);
    }

    void InfoTagVideo::setAvailableFanart(const std::vector<Properties>& images)
    {
      Access lock(*this, false, true);
      setAvailableFanartRaw(lock.Get(), images);
    }

    void InfoTagVideo::setDbIdRaw(CVideoInfoTag* infoTag, int dbId)
    {
      infoTag->m_iDbId = dbId;
    }

    void InfoTagVideo::setUniqueIDRaw(CVideoInfoTag* infoTag,
                                      const String& uniqueID,
                                      const String& type /* = "" */,
                                      bool isDefault /* = false */)
    {
      infoTag->SetUniqueID(uniqueID, type, isDefault);
    }

    void InfoTagVideo::setUniqueIDsRaw(CVideoInfoTag* infoTag,
                                       std::map<String, String, std::less<>> uniqueIDs,
                                       const String& defaultUniqueID /* = "" */)
    {
      infoTag->SetUniqueIDs(uniqueIDs);
      auto defaultUniqueIDEntry = uniqueIDs.find(defaultUniqueID);
      if (defaultUniqueIDEntry != uniqueIDs.end())
        infoTag->SetUniqueID(defaultUniqueIDEntry->second, defaultUniqueIDEntry->first, true);
    }

    void InfoTagVideo::setYearRaw(CVideoInfoTag* infoTag, int year)
    {
      infoTag->SetYear(year);
    }

    void InfoTagVideo::setEpisodeRaw(CVideoInfoTag* infoTag, int episode)
    {
      infoTag->m_iEpisode = episode;
    }

    void InfoTagVideo::setSeasonRaw(CVideoInfoTag* infoTag, int season)
    {
      infoTag->m_iSeason = season;
    }

    void InfoTagVideo::setSortEpisodeRaw(CVideoInfoTag* infoTag, int sortEpisode)
    {
      infoTag->m_iSpecialSortEpisode = sortEpisode;
    }

    void InfoTagVideo::setSortSeasonRaw(CVideoInfoTag* infoTag, int sortSeason)
    {
      infoTag->m_iSpecialSortSeason = sortSeason;
    }

    void InfoTagVideo::setEpisodeGuideRaw(CVideoInfoTag* infoTag, const String& episodeGuide)
    {
      infoTag->SetEpisodeGuide(episodeGuide);
    }

    void InfoTagVideo::setTop250Raw(CVideoInfoTag* infoTag, int top250)
    {
      infoTag->m_iTop250 = top250;
    }

    void InfoTagVideo::setSetIdRaw(CVideoInfoTag* infoTag, int setId)
    {
      infoTag->m_set.SetID(setId);
    }

    void InfoTagVideo::setTrackNumberRaw(CVideoInfoTag* infoTag, int trackNumber)
    {
      infoTag->m_iTrack = trackNumber;
    }

    void InfoTagVideo::setRatingRaw(CVideoInfoTag* infoTag,
                                    float rating,
                                    int votes /* = 0 */,
                                    const std::string& type /* = "" */,
                                    bool isDefault /* = false */)
    {
      infoTag->SetRating(rating, votes, type, isDefault);
    }

    void InfoTagVideo::setRatingsRaw(CVideoInfoTag* infoTag,
                                     const std::map<String, Tuple<float, int>>& ratings,
                                     const String& defaultRating /* = "" */)
    {
      RatingMap ratingMap;
      for (const auto& rating : ratings)
        ratingMap.emplace(rating.first, CRating{rating.second.first(), rating.second.second()});

      infoTag->SetRatings(std::move(ratingMap), defaultRating);
    }

    void InfoTagVideo::setUserRatingRaw(CVideoInfoTag* infoTag, int userRating)
    {
      infoTag->m_iUserRating = userRating;
    }

    void InfoTagVideo::setPlaycountRaw(CVideoInfoTag* infoTag, int playcount)
    {
      infoTag->SetPlayCount(playcount);
    }

    void InfoTagVideo::setMpaaRaw(CVideoInfoTag* infoTag, const String& mpaa)
    {
      infoTag->SetMPAARating(mpaa);
    }

    void InfoTagVideo::setPlotRaw(CVideoInfoTag* infoTag, const String& plot)
    {
      infoTag->SetPlot(plot);
    }

    void InfoTagVideo::setPlotOutlineRaw(CVideoInfoTag* infoTag, const String& plotOutline)
    {
      infoTag->SetPlotOutline(plotOutline);
    }

    void InfoTagVideo::setTitleRaw(CVideoInfoTag* infoTag, const String& title)
    {
      infoTag->SetTitle(title);
    }

    void InfoTagVideo::setOriginalTitleRaw(CVideoInfoTag* infoTag, const String& originalTitle)
    {
      infoTag->SetOriginalTitle(originalTitle);
    }

    bool InfoTagVideo::setOriginalLanguageRaw(CVideoInfoTag* infoTag, const String& language)
    {
      if (!infoTag->SetOriginalLanguage(language,
                                        CVideoInfoTag::LanguageTagSource::SOURCE_EXTERNAL))
      {
        CLog::LogF(LOGWARNING, "the language {} is not recognized", language);
        return false;
      }
      return true;
    }

    void InfoTagVideo::setSortTitleRaw(CVideoInfoTag* infoTag, const String& sortTitle)
    {
      infoTag->SetSortTitle(sortTitle);
    }

    void InfoTagVideo::setTagLineRaw(CVideoInfoTag* infoTag, const String& tagLine)
    {
      infoTag->SetTagLine(tagLine);
    }

    void InfoTagVideo::setTvShowTitleRaw(CVideoInfoTag* infoTag, const String& tvshowTitle)
    {
      infoTag->SetShowTitle(tvshowTitle);
    }

    void InfoTagVideo::setTvShowStatusRaw(CVideoInfoTag* infoTag, const String& tvshowStatus)
    {
      infoTag->SetStatus(tvshowStatus);
    }

    void InfoTagVideo::setGenresRaw(CVideoInfoTag* infoTag, std::vector<String> genre)
    {
      infoTag->SetGenre(std::move(genre));
    }

    void InfoTagVideo::setCountriesRaw(CVideoInfoTag* infoTag, std::vector<String> countries)
    {
      infoTag->SetCountry(std::move(countries));
    }

    void InfoTagVideo::setDirectorsRaw(CVideoInfoTag* infoTag, std::vector<String> directors)
    {
      infoTag->SetDirector(std::move(directors));
    }

    void InfoTagVideo::setStudiosRaw(CVideoInfoTag* infoTag, std::vector<String> studios)
    {
      infoTag->SetStudio(std::move(studios));
    }

    void InfoTagVideo::setWritersRaw(CVideoInfoTag* infoTag, std::vector<String> writers)
    {
      infoTag->SetWritingCredits(std::move(writers));
    }

    void InfoTagVideo::setDurationRaw(CVideoInfoTag* infoTag, int duration)
    {
      infoTag->SetDuration(duration);
    }

    void InfoTagVideo::setPremieredRaw(CVideoInfoTag* infoTag, const String& premiered)
    {
      CDateTime premieredDate;
      premieredDate.SetFromDateString(premiered);
      infoTag->SetPremiered(premieredDate);
    }

    void InfoTagVideo::setSetRaw(CVideoInfoTag* infoTag, const String& set)
    {
      infoTag->SetSet(set);
    }

    void InfoTagVideo::setSetOverviewRaw(CVideoInfoTag* infoTag, const String& setOverview)
    {
      infoTag->SetSetOverview(setOverview);
    }

    void InfoTagVideo::setTagsRaw(CVideoInfoTag* infoTag, std::vector<String> tags)
    {
      infoTag->SetTags(std::move(tags));
    }

    void InfoTagVideo::setVideoAssetTitleRaw(CVideoInfoTag* infoTag, const String& videoAssetTitle)
    {
      infoTag->GetAssetInfo().SetTitle(videoAssetTitle);
    }

    void InfoTagVideo::setProductionCodeRaw(CVideoInfoTag* infoTag, const String& productionCode)
    {
      infoTag->SetProductionCode(productionCode);
    }

    void InfoTagVideo::setFirstAiredRaw(CVideoInfoTag* infoTag, const String& firstAired)
    {
      CDateTime firstAiredDate;
      firstAiredDate.SetFromDateString(firstAired);
      infoTag->m_firstAired = firstAiredDate;
    }

    void InfoTagVideo::setLastPlayedRaw(CVideoInfoTag* infoTag, const String& lastPlayed)
    {
      CDateTime lastPlayedDate;
      lastPlayedDate.SetFromDBDateTime(lastPlayed);
      infoTag->m_lastPlayed = lastPlayedDate;
    }

    void InfoTagVideo::setAlbumRaw(CVideoInfoTag* infoTag, const String& album)
    {
      infoTag->SetAlbum(album);
    }

    void InfoTagVideo::setVotesRaw(CVideoInfoTag* infoTag, int votes)
    {
      infoTag->SetVotes(votes);
    }

    void InfoTagVideo::setTrailerRaw(CVideoInfoTag* infoTag, const String& trailer)
    {
      infoTag->SetTrailer(trailer);
    }

    void InfoTagVideo::setPathRaw(CVideoInfoTag* infoTag, const String& path)
    {
      infoTag->SetPath(path);
    }

    void InfoTagVideo::setFilenameAndPathRaw(CVideoInfoTag* infoTag, const String& filenameAndPath)
    {
      infoTag->SetFileNameAndPath(filenameAndPath);
    }

    void InfoTagVideo::setIMDBNumberRaw(CVideoInfoTag* infoTag, const String& imdbNumber)
    {
      infoTag->SetUniqueID(imdbNumber);
    }

    void InfoTagVideo::setDateAddedRaw(CVideoInfoTag* infoTag, const String& dateAdded)
    {
      CDateTime dateAddedDate;
      dateAddedDate.SetFromDBDateTime(dateAdded);
      infoTag->m_dateAdded = dateAddedDate;
    }

    void InfoTagVideo::setMediaTypeRaw(CVideoInfoTag* infoTag, const String& mediaType)
    {
      if (CMediaTypes::IsValidMediaType(mediaType))
        infoTag->m_type = mediaType;
    }

    void InfoTagVideo::setShowLinksRaw(CVideoInfoTag* infoTag, std::vector<String> showLinks)
    {
      infoTag->SetShowLink(std::move(showLinks));
    }

    void InfoTagVideo::setArtistsRaw(CVideoInfoTag* infoTag, std::vector<String> artists)
    {
      infoTag->m_artist = std::move(artists);
    }

    void InfoTagVideo::setCastRaw(CVideoInfoTag* infoTag, std::vector<SActorInfo> cast)
    {
      infoTag->m_cast = std::move(cast);
    }

    void InfoTagVideo::setResumePointRaw(CVideoInfoTag* infoTag,
                                         double time,
                                         double totalTime /* = 0.0 */)
    {
      auto resumePoint = infoTag->GetResumePoint();
      resumePoint.timeInSeconds = time;
      if (totalTime > 0.0)
        resumePoint.totalTimeInSeconds = totalTime;
      infoTag->SetResumePoint(resumePoint);
    }

    void InfoTagVideo::addSeasonRaw(CVideoInfoTag* infoTag,
                                    int number,
                                    std::string name /* = "" */,
                                    std::string plot /* = "" */)
    {
      infoTag->m_seasons[number].m_name = std::move(name);
      infoTag->m_seasons[number].m_plot = std::move(plot);
    }

    void InfoTagVideo::addSeasonsRaw(
        CVideoInfoTag* infoTag, const std::vector<Tuple<int, std::string, std::string>>& seasons)
    {
      for (const auto& season : seasons)
        addSeasonRaw(infoTag, season.first(), season.second(), season.third());
    }

    void InfoTagVideo::addStreamRaw(CVideoInfoTag* infoTag, CStreamDetail* stream)
    {
      stream->SetSource(CStreamDetail::EXTERNAL);
      infoTag->m_streamDetails.AddStream(stream);
    }

    void InfoTagVideo::finalizeStreamsRaw(CVideoInfoTag* infoTag)
    {
      infoTag->m_streamDetails.DetermineBestStreams();
    }

    void InfoTagVideo::addAvailableArtworkRaw(CVideoInfoTag* infoTag,
                                              const std::string& url,
                                              const std::string& art_type,
                                              const std::string& preview,
                                              const std::string& referrer,
                                              const std::string& cache,
                                              bool post,
                                              bool isgz,
                                              int season)
    {
      infoTag->m_strPictureURL.AddParsedUrl(url, art_type, preview, referrer, cache, post, isgz,
                                            season);
    }

    void InfoTagVideo::setAvailableFanartRaw(CVideoInfoTag* infoTag,
                                             const std::vector<Properties>& images)
    {
      infoTag->m_fanart.Clear();
      for (const auto& dictionary : images)
      {
        auto getValue = [&](std::string_view str) -> const std::string&
        {
          const auto iter = dictionary.find(str);
          if (iter != dictionary.end())
            return iter->second;
          else
            return StringUtils::Empty;
        };

        if (const std::string& image = getValue("image"); !image.empty())
        {
          const std::string& preview = getValue("preview");
          const std::string& colors = getValue("colors");
          infoTag->m_fanart.AddFanart(image, preview, colors);
        }
      }
      infoTag->m_fanart.Pack();
    }
  }
}
