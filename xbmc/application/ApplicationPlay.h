/*
 *  Copyright (C) 2025 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "FileItem.h"
#include "cores/IPlayer.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

class CApplicationStackHelper;
class CApplicationPlayer;

// This is preparation authority only, not player admission or active playback identity.
struct CPlaybackMimePreparation
{
  static bool CanPrepare(const CFileItem& item);

  CPlaybackMimePreparation(const CFileItem& item, int profile, std::string agent, bool windowed)
    : original(item), prepared(item), profileId(profile), userAgent(std::move(agent)), windowed(windowed)
  {
  }

  const CFileItem original;
  CFileItem prepared;
  CPlaybackMimeTypeObservation observation;
  const int profileId;
  const std::string userAgent;
  const bool windowed;
  std::atomic_bool cancelled{false};
  std::atomic<unsigned int> jobId{0};
  bool profileAdmitted{false}; // Published only by the completion message.
  bool attempted{false};

  bool Matches(const CFileItem& item, const std::string& agent) const
  {
    return attempted && item.GetPath() == original.GetPath() &&
           item.GetDynPath() == original.GetDynPath() && item.GetMimeType().empty() &&
           item.ContentLookup() == original.ContentLookup() && agent == userAgent;
  }
};

class CPlaybackMimePreparationAuthority
{
public:
  std::shared_ptr<CPlaybackMimePreparation> Replace(std::shared_ptr<CPlaybackMimePreparation> next)
  {
    std::lock_guard lock(m_mutex);
    auto old = std::exchange(m_current, std::move(next));
    if (old)
      old->cancelled.store(true);
    return old;
  }

  bool Consume(const std::shared_ptr<CPlaybackMimePreparation>& request)
  {
    std::lock_guard lock(m_mutex);
    if (!request || request != m_current || request->cancelled.load())
      return false;
    m_current.reset();
    return true;
  }

private:
  std::mutex m_mutex;
  std::shared_ptr<CPlaybackMimePreparation> m_current;
};

/*!
 * \brief Helper class to gather all playback details for a file item.
 * Usage: Construct with stack helper → call GatherPlaybackDetails() → retrieve results via getters
 */
class CApplicationPlay
{
public:
  CApplicationPlay(CApplicationStackHelper& stackHelper,
                   const CApplicationPlayer& admissionOwner)
    : m_stackHelper(stackHelper), m_admissionOwner(admissionOwner)
  {
  }
  CApplicationPlay() = delete;

  // The owner and the worker must obey the same content lookup contract.
  static void FillInitialMimeType(CFileItem& item, CPlaybackMimeTypeObservation& observation);

  enum class GatherPlaybackDetailsResult : uint8_t
  {
    RESULT_SUCCESS, // all details gathered
    RESULT_ERROR, // not all details gathered
    RESULT_NO_PLAYLIST_SELECTED, // playlist required, but none selected
  };

  /*!
   * \brief Gathers all details needed to play the given item.
   * This includes resolving the item to get the item that actually shall be played, determining
   * the player to be used and the player options.
   * \param item The file item to play
   * \param player The default player to be used for playback
   * \param restart A flag indicating whether file shall be played from the beginning, ignoring
   * possibly existing resume points.
   * \return the result
   */
  GatherPlaybackDetailsResult GatherPlaybackDetails(const CFileItem& item,
                                                    std::string player,
                                                    bool restart,
                                                    const CPlaybackMimePreparation* preparation = nullptr,
                                                    std::optional<bool> windowed = std::nullopt);

  /*!
   * \brief Get the resolved item, that is to be used for playback.
   * \return the item.
   */
  const CFileItem& GetResolvedItem() const { return m_item; }

  /*!
   * \brief Get the player for playback of the resolved item.
   * \return the player.
   */
  const std::string& GetResolvedPlayer() const { return m_player; }

  /*!
   * \brief Get the player options for playback of the resolved item.
   * \return the options.
   */
  const CPlayerOptions& GetPlayerOptions() const { return m_options; }

private:
  /*!
   * \brief Resolves m_item's vfs dynpath to an actual file path.
   * \return true if resolved successfully, false otherwise
   */
  bool ResolvePath();

  /*!
   * \brief Determines if there is a resume point for m_item, updates the player options accordingly.
   * Also resolves a removable media path if needed
   */
  void GetOptionsAndUpdateItem();

  /*!
   * \brief If m_item is a bluray that has not been played before and simple menu is enabled, then
   * prompt user to select playlist.
   * \return false if user cancels playlist selection, true otherwise
   */
  bool GetPlaylistIfDisc();

  /*!
   * \brief Determine if playback should go fullscreen based on media type and settings
   */
  void DetermineFullScreen(std::optional<bool> windowed);

  CApplicationStackHelper& m_stackHelper;
  const CApplicationPlayer& m_admissionOwner;
  CFileItem m_item;
  std::string m_player;
  CPlayerOptions m_options;
};
