/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "dbwrappers/Database.h"
#include "dbwrappers/DatabaseQuery.h"
#include "settings/dialogs/GUIDialogSettingsManualBase.h"
#include "settings/lib/SettingType.h"
#include "utils/DatabaseUtils.h"

#include <array>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

class CDbUrl;
class CFileItemList;
class CGUIListItem;
class CGUIWindow;
class CSetting;
namespace KODI::PLAYLIST
{
class CSmartPlaylist;
class CSmartPlaylistRule;
} // namespace KODI::PLAYLIST
struct StringSettingOption;

class CGUIDialogMediaFilter : public CGUIDialogSettingsManualBase
{
public:
  CGUIDialogMediaFilter();
  ~CGUIDialogMediaFilter() override;

  // specializations of CGUIControl
  bool OnMessage(CGUIMessage &message) override;

  static void ShowAndEditMediaFilter(const std::string& path,
                                     const KODI::PLAYLIST::CSmartPlaylist& filter,
                                     int ownerId,
                                     std::shared_ptr<CGUIListItem> token);

  struct Filter
  {
    std::string mediaType;
    Field field;
    uint32_t label;
    SettingType settingType;
    std::string controlType;
    std::string controlFormat;
    CDatabaseQueryRule::SearchOperator ruleOperator;
    std::shared_ptr<CSetting> setting = nullptr;
    KODI::PLAYLIST::CSmartPlaylistRule* rule = nullptr;
    void* data = nullptr;
    std::vector<std::string> facetOptions{};
  };

protected:
  // specializations of CGUIWindow
  void OnWindowLoaded() override;
  void OnInitWindow() override;

  // implementations of ISettingCallback
  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override;
  void OnClick(const BaseSettingControlPtr& control) override;

  // specialization of CGUIDialogSettingsBase
  bool AllowResettingSettings() const override { return false; }
  bool Save() override { return true; }
  std::chrono::milliseconds GetDelayMs() const override { return std::chrono::milliseconds(500); }

  // specialization of CGUIDialogSettingsManualBase
  void SetupView() override;
  void InitializeSettings() override;

  bool SetPath(const std::string &path);
  void UpdateControls();
  // Owner-only admission state; the worker accesses only its private request.
  using IntegerRanges = std::map<Field, std::array<int, 3>>;
  struct FacetCountRequest
  {
    std::shared_ptr<CGUIListItem> token;
    std::weak_ptr<CGUIWindow> window;
    std::string draft;
    std::string path;
    std::string mediaType;
    std::map<std::string, Field> fields;
    std::map<std::string, int> counts;
    // Nonzero only for a deliberate picker request, never for a count batch.
    int pickerControl{0};
    int focusControl{0};
    std::map<std::string, std::vector<std::string>> options;
    // Range preparation is an initial-open transaction, not a live control update.
    std::weak_ptr<CGUIWindow> filterOwner;
    std::shared_ptr<CGUIListItem> editToken;
    IntegerRanges ranges;
    std::atomic_bool cancelled{false};
  };
  class FacetCountPreparation
  {
  public:
    void Submit(std::shared_ptr<FacetCountRequest> request)
    {
      Invalidate();
      m_pending = std::move(request);
    }
    void Invalidate()
    {
      if (m_pending)
        m_pending->cancelled.store(true);
      m_pending.reset();
    }
    std::shared_ptr<FacetCountRequest> Start();
    std::shared_ptr<FacetCountRequest> Complete(const std::shared_ptr<CGUIListItem>& token);
    bool Matches(const FacetCountRequest& request) const;

  private:
    std::shared_ptr<FacetCountRequest> m_pending;
    std::shared_ptr<FacetCountRequest> m_running;
  };
  void StartFacetCountPreparation();
  void CompleteFacetCountPreparation(const CGUIMessage& message);
  void ApplyFacetCounts(const std::map<std::string, int>& counts);
  static int ReadFacetCount(const CFileItemList& items, Field field);
  static bool QueryFacetSnapshot(const std::string& path,
                                 const std::string& mediaType,
                                 const KODI::PLAYLIST::CSmartPlaylist& draft,
                                 Field field,
                                 CFileItemList& items,
                                 bool countOnly);
  FacetCountPreparation m_facetCounts;
  // Separate bounded lane: an intentional picker must not wait behind all facet counts.
  FacetCountPreparation m_facetPicker;
  void StartFacetPickerPreparation();
  void CompleteFacetPickerPreparation(const CGUIMessage& message);
  bool IsCurrentFacetPicker(const FacetCountRequest& request) const;
  static std::vector<std::string> ReadFacetOptions(CFileItemList& items);
  static bool AcceptFacetPickerOptions(Filter& filter,
                                       const FacetCountRequest& request,
                                       const std::string& settingId);
  FacetCountPreparation m_rangePreparation;
  IntegerRanges m_preparedRanges;
  void PrepareInitialRanges();
  void StartRangePreparation();
  void CompleteRangePreparation(const CGUIMessage& message);
  void OpenPreparedRanges(const FacetCountRequest& request);
  bool IsCurrentRangeOpen(const FacetCountRequest& request) const;
  static bool IsDynamicRange(Field field);
  using RangeQuery = std::function<bool(const std::string&, const std::string&, int&, int&,
                                        const CDatabase::Filter&)>;
  static bool ResolveIntegerRange(const std::string& mediaType, Field field,
                                  int& min, int& interval, int& max, const RangeQuery& query);
  static bool ReadPreparedIntegerRange(const std::string& mediaType, Field field,
                                       const IntegerRanges& ranges, int& min, int& interval,
                                       int& max);
  void TriggerFilter() const;
  void Reset(bool filtersOnly = false);

  int GetItems(const Filter &filter, std::vector<std::string> &items, bool countOnly = false);
  virtual bool QueryFacetItems(const Filter& filter, CFileItemList& items, bool countOnly);
  void GetFacetOptions(Filter& filter, std::vector<std::string>& items);
  bool GetRange(const Filter& filter, float& min, float& interval, float& max);
  static bool QueryRangeSnapshot(const std::string& path,
                                 const std::string& mediaType,
                                 const std::string& table,
                                 const std::string& field,
                                 int& min,
                                 int& max,
                                 const CDatabase::Filter& filter);

  KODI::PLAYLIST::CSmartPlaylistRule* AddRule(
      Field field,
      CDatabaseQueryRule::SearchOperator ruleOperator =
          CDatabaseQueryRule::SearchOperator::OPERATOR_CONTAINS);
  void DeleteRule(Field field);

  void GetStringListOptions(const std::shared_ptr<const CSetting>& setting,
                            std::vector<StringSettingOption>& list,
                            std::string& current);

  CDbUrl* m_dbUrl;
  std::string m_mediaType;
  std::unique_ptr<KODI::PLAYLIST::CSmartPlaylist> m_filter;
  int m_filterOwnerId{0};
  std::shared_ptr<CGUIListItem> m_filterEditToken;
  std::map<std::string, Filter> m_filters;
};
