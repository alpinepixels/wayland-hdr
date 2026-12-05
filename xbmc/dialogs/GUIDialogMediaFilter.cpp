/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogMediaFilter.h"

#include "DbUrl.h"
#include "FileItem.h"
#include "FileItemList.h"
#include "GUIUserMessages.h"
#include "ServiceBroker.h"
#include "XBDateTime.h"
#include "application/Application.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "jobs/JobManager.h"
#include "music/MusicDatabase.h"
#include "music/MusicDbUrl.h"
#include "playlists/SmartPlayList.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/SettingControl.h"
#include "settings/SettingUtils.h"
#include "settings/lib/Setting.h"
#include "settings/lib/SettingDefinitions.h"
#include "settings/windows/GUIControlSettings.h"
#include "utils/SortUtils.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "video/VideoDatabase.h"
#include "video/VideoDbUrl.h"
#include "windows/GUIMediaWindow.h"

#include <algorithm>
#include <limits>

using namespace KODI;

#define CONTROL_HEADING             2

#define CONTROL_OKAY_BUTTON        28
#define CONTROL_CANCEL_BUTTON      29
#define CONTROL_CLEAR_BUTTON       30

#define CHECK_ALL                  -1
#define CHECK_NO                    0
#define CHECK_YES                   1
#define CHECK_LABEL_ALL           593
#define CHECK_LABEL_NO            106
#define CHECK_LABEL_YES           107

using enum CDatabaseQueryRule::SearchOperator;

// clang-format off
static const CGUIDialogMediaFilter::Filter filterList[] = {
  {      "movies",          Field::TITLE,   556,  SettingType::String,   "edit",   "string",   OPERATOR_CONTAINS },
  {      "movies",         Field::RATING,   563,  SettingType::Number,  "range",  "number",   OPERATOR_BETWEEN },
  {      "movies",    Field::USER_RATING, 38018, SettingType::Integer,  "range",  "integer",  OPERATOR_BETWEEN },
  {      "movies",    Field::IN_PROGRESS,   575, SettingType::Integer, "toggle", "",         OPERATOR_FALSE },
  {      "movies",           Field::YEAR,   562, SettingType::Integer,  "range",  "integer",  OPERATOR_BETWEEN },
  {      "movies",            Field::TAG, 20459,    SettingType::List,   "list",   "string",   OPERATOR_EQUALS },
  {      "movies",          Field::GENRE,   515,    SettingType::List,   "list",   "string",   OPERATOR_EQUALS },
  {      "movies",          Field::ACTOR, 20337,    SettingType::List,   "list",   "string",   OPERATOR_EQUALS },
  {      "movies",       Field::DIRECTOR, 20339,    SettingType::List,   "list",   "string",   OPERATOR_EQUALS },
  {      "movies",         Field::STUDIO,   572,    SettingType::List,   "list",   "string",   OPERATOR_EQUALS },

  {     "tvshows",          Field::TITLE,   556,  SettingType::String,   "edit",  "string",   OPERATOR_CONTAINS },
  {     "tvshows",         Field::RATING,   563,  SettingType::Number,  "range",  "number",   OPERATOR_BETWEEN },
  {     "tvshows",    Field::USER_RATING, 38018, SettingType::Integer,  "range", "integer",  OPERATOR_BETWEEN },
  {     "tvshows",    Field::IN_PROGRESS,   575, SettingType::Integer, "toggle",        "",         OPERATOR_FALSE },
  {     "tvshows",           Field::YEAR,   562, SettingType::Integer,  "range", "integer",  OPERATOR_BETWEEN },
  {     "tvshows",            Field::TAG, 20459,    SettingType::List,   "list",  "string",   OPERATOR_EQUALS },
  {     "tvshows",          Field::GENRE,   515,    SettingType::List,   "list",  "string",   OPERATOR_EQUALS },
  {     "tvshows",          Field::ACTOR, 20337,    SettingType::List,   "list",  "string",   OPERATOR_EQUALS },
  {     "tvshows",       Field::DIRECTOR, 20339,    SettingType::List,   "list",  "string",   OPERATOR_EQUALS },
  {     "tvshows",         Field::STUDIO,   572,    SettingType::List,   "list",  "string",   OPERATOR_EQUALS },

  {    "episodes",          Field::TITLE,   556,  SettingType::String,   "edit",  "string", OPERATOR_CONTAINS },
  {    "episodes",         Field::RATING,   563,  SettingType::Number,  "range",  "number",  OPERATOR_BETWEEN },
  {    "episodes",    Field::USER_RATING, 38018, SettingType::Integer,  "range", "integer",  OPERATOR_BETWEEN },
  {    "episodes",       Field::AIR_DATE, 20416, SettingType::Integer,  "range",    "date",  OPERATOR_BETWEEN },
  {    "episodes",    Field::IN_PROGRESS,   575, SettingType::Integer, "toggle",        "",    OPERATOR_FALSE },
  {    "episodes",          Field::ACTOR, 20337,    SettingType::List,   "list",  "string",   OPERATOR_EQUALS },
  {    "episodes",       Field::DIRECTOR, 20339,    SettingType::List,   "list",  "string",   OPERATOR_EQUALS },

  { "musicvideos",          Field::TITLE,   556,  SettingType::String,   "edit",  "string", OPERATOR_CONTAINS },
  { "musicvideos",         Field::RATING,   563,  SettingType::Number,  "range",  "number",  OPERATOR_BETWEEN },
  { "musicvideos",    Field::USER_RATING, 38018, SettingType::Integer,  "range", "integer",  OPERATOR_BETWEEN },
  { "musicvideos",         Field::ARTIST,   557,    SettingType::List,   "list",  "string",   OPERATOR_EQUALS },
  { "musicvideos",          Field::ALBUM,   558,    SettingType::List,   "list",  "string",   OPERATOR_EQUALS },
  { "musicvideos",           Field::YEAR,   562, SettingType::Integer,  "range", "integer",  OPERATOR_BETWEEN },
  { "musicvideos",            Field::TAG, 20459,    SettingType::List,   "list",  "string",   OPERATOR_EQUALS },
  { "musicvideos",          Field::GENRE,   515,    SettingType::List,   "list",  "string",   OPERATOR_EQUALS },
  { "musicvideos",       Field::DIRECTOR, 20339,    SettingType::List,   "list",  "string",   OPERATOR_EQUALS },
  { "musicvideos",         Field::STUDIO,   572,    SettingType::List,   "list",  "string",   OPERATOR_EQUALS },

  {     "artists",         Field::ARTIST,   557,  SettingType::String,   "edit",  "string", OPERATOR_CONTAINS },
  {     "artists",         Field::SOURCE, 39030,    SettingType::List,   "list",  "string",   OPERATOR_EQUALS },
  {     "artists",          Field::GENRE,   515,    SettingType::List,   "list",  "string",   OPERATOR_EQUALS },
  {     "artists",          Field::MOODS,   175,  SettingType::String,   "edit",  "string", OPERATOR_CONTAINS },
  {     "artists",         Field::STYLES,   176,  SettingType::String,   "edit",  "string", OPERATOR_CONTAINS },
  {     "artists",    Field::INSTRUMENTS, 21892,  SettingType::String,   "edit",  "string", OPERATOR_CONTAINS },
  {     "artists",    Field::ARTIST_TYPE,   564,  SettingType::String,   "edit",  "string",   OPERATOR_EQUALS },
  {     "artists",         Field::GENDER, 39025,  SettingType::String,   "edit",  "string",   OPERATOR_EQUALS },
  {     "artists", Field::DISAMBIGUATION, 39026,  SettingType::String,   "edit",  "string", OPERATOR_CONTAINS },
  {     "artists",      Field::BIOGRAPHY, 21887,  SettingType::String,   "edit",  "string", OPERATOR_CONTAINS },
  {     "artists",           Field::BORN, 21893,  SettingType::String,   "edit",  "string", OPERATOR_CONTAINS },
  {     "artists",    Field::BAND_FORMED, 21894,  SettingType::String,   "edit",  "string", OPERATOR_CONTAINS },
  {     "artists",      Field::DISBANDED, 21896,  SettingType::String,   "edit",  "string", OPERATOR_CONTAINS },
  {     "artists",           Field::DIED, 21897,  SettingType::String,   "edit",  "string", OPERATOR_CONTAINS },

  {      "albums",          Field::ALBUM,   556,  SettingType::String,   "edit",  "string", OPERATOR_CONTAINS },
  {      "albums",     Field::DISC_TITLE, 38076,  SettingType::String,   "edit",  "string", OPERATOR_CONTAINS },
  {      "albums",   Field::ALBUM_ARTIST,   566,    SettingType::List,   "list",  "string",   OPERATOR_EQUALS },
  {      "albums",         Field::SOURCE, 39030,    SettingType::List,   "list",  "string",   OPERATOR_EQUALS },
  {      "albums",         Field::RATING,   563,  SettingType::Number,  "range",  "number",  OPERATOR_BETWEEN },
  {      "albums",    Field::USER_RATING, 38018, SettingType::Integer,  "range", "integer",  OPERATOR_BETWEEN },
  {      "albums",     Field::ALBUM_TYPE,   564,    SettingType::List,   "list",  "string",   OPERATOR_EQUALS },
  {      "albums",           Field::YEAR,   562, SettingType::Integer,  "range", "integer",  OPERATOR_BETWEEN },
  {      "albums",          Field::GENRE,   515,    SettingType::List,   "list",  "string",   OPERATOR_EQUALS },
  {      "albums",    Field::MUSIC_LABEL, 21899,    SettingType::List,   "list",  "string",   OPERATOR_EQUALS },
  {      "albums",    Field::COMPILATION,   204, SettingType::Boolean, "toggle",        "",    OPERATOR_FALSE },
  {      "albums",      Field::IS_BOXSET, 38074, SettingType::Boolean, "toggle",        "",    OPERATOR_FALSE },
  {      "albums",      Field::ORIG_YEAR, 38078,  SettingType::String,   "edit",  "string", OPERATOR_CONTAINS },

  {       "songs",          Field::TITLE,   556,  SettingType::String,   "edit",  "string", OPERATOR_CONTAINS },
  {       "songs",          Field::ALBUM,   558,    SettingType::List,   "list",  "string",   OPERATOR_EQUALS },
  {       "songs",     Field::DISC_TITLE, 38076,  SettingType::String,   "edit",  "string", OPERATOR_CONTAINS },
  {       "songs",         Field::ARTIST,   557,    SettingType::List,   "list",  "string",   OPERATOR_EQUALS },
  {       "songs",           Field::TIME,   180, SettingType::Integer,  "range",    "time",  OPERATOR_BETWEEN },
  {       "songs",         Field::RATING,   563,  SettingType::Number,  "range",  "number",  OPERATOR_BETWEEN },
  {       "songs",    Field::USER_RATING, 38018, SettingType::Integer,  "range", "integer",  OPERATOR_BETWEEN },
  {       "songs",           Field::YEAR,   562, SettingType::Integer,  "range", "integer",  OPERATOR_BETWEEN },
  {       "songs",          Field::GENRE,   515,    SettingType::List,   "list",  "string",   OPERATOR_EQUALS },
  {       "songs",      Field::PLAYCOUNT,   567, SettingType::Integer,  "range", "integer",  OPERATOR_BETWEEN },
  {       "songs",         Field::SOURCE, 39030,    SettingType::List,   "list",  "string",   OPERATOR_EQUALS }
};
// clang-format on

CGUIDialogMediaFilter::CGUIDialogMediaFilter()
  : CGUIDialogSettingsManualBase(WINDOW_DIALOG_MEDIA_FILTER, "DialogSettings.xml"),
    m_dbUrl(NULL)
{ }

CGUIDialogMediaFilter::~CGUIDialogMediaFilter()
{
  Reset();
}

bool CGUIDialogMediaFilter::OnMessage(CGUIMessage& message)
{
  switch (message.GetMessage())
  {
    case GUI_MSG_CLICKED:
    {
      if (message.GetSenderId()== CONTROL_CLEAR_BUTTON)
      {
        m_facetCounts.Invalidate();
        m_facetPicker.Invalidate();
        m_filter->Reset();
        m_filter->SetType(m_mediaType);

        for (auto& filter : m_filters)
        {
          filter.second.rule = nullptr;
          filter.second.setting->Reset();
        }

        TriggerFilter();
        UpdateControls();
        return true;
      }
      break;
    }

    case GUI_MSG_REFRESH_LIST:
    {
      TriggerFilter();
      UpdateControls();
      break;
    }

    case GUI_MSG_FOCUSED:
    {
      const int previousFocus = GetFocusedControlID();
      const bool handled = CGUIDialogSettingsManualBase::OnMessage(message);
      if (GetFocusedControlID() != previousFocus)
        m_facetPicker.Invalidate();
      return handled;
    }

    case GUI_MSG_MEDIA_FILTER_RANGES_READY:
      CompleteRangePreparation(message);
      return true;

    case GUI_MSG_MEDIA_FILTER_FACET_PICKER_READY:
      CompleteFacetPickerPreparation(message);
      return true;

    case GUI_MSG_MEDIA_FILTER_FACET_COUNTS_READY:
      CompleteFacetCountPreparation(message);
      return true;

    case GUI_MSG_WINDOW_DEINIT:
    {
      Reset();
      break;
    }

    default:
      break;
  }

  return CGUIDialogSettingsManualBase::OnMessage(message);
}

void CGUIDialogMediaFilter::ShowAndEditMediaFilter(
    const std::string& path,
    const PLAYLIST::CSmartPlaylist& filter,
    int ownerId,
    std::shared_ptr<CGUIListItem> token)
{
  CGUIDialogMediaFilter *dialog = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogMediaFilter>(WINDOW_DIALOG_MEDIA_FILTER);
  if (dialog == NULL || dialog->IsDialogRunning() || dialog->IsWindowClosing())
    return;

  // Serialize the rule graph rather than sharing mutable rule pointers with
  // the published playlist or a query worker.
  std::string json;
  auto draft = std::make_unique<PLAYLIST::CSmartPlaylist>();
  if (!filter.SaveAsJson(json) || !draft->LoadFromJson(json))
    return;
  // initialize and show the dialog
  dialog->Initialize();
  dialog->Reset();
  dialog->m_filter = std::move(draft);
  dialog->m_filterOwnerId = ownerId;
  dialog->m_filterEditToken = token;

  // must be called after setting the filter/smartplaylist
  if (!dialog->SetPath(path))
  {
    dialog->Reset();
    return;
  }

  dialog->PrepareInitialRanges();
}

void CGUIDialogMediaFilter::PrepareInitialRanges()
{
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  auto request = std::make_shared<FacetCountRequest>();
  request->window = manager.GetWindowShared(GetID());
  request->filterOwner = manager.GetWindowShared(m_filterOwnerId);
  request->token = std::make_shared<CFileItem>();
  request->editToken = m_filterEditToken;
  request->path = m_dbUrl->ToString();
  request->mediaType = m_mediaType;
  if (!m_filter->SaveAsJson(request->draft))
    return;
  for (const auto& filter : filterList)
  {
    if (filter.mediaType == m_mediaType && filter.controlType == "range" &&
        filter.settingType == SettingType::Integer && IsDynamicRange(filter.field))
      request->fields.emplace(std::to_string(static_cast<int>(filter.field)), filter.field);
  }
  if (!IsCurrentRangeOpen(*request))
    return;
  if (request->fields.empty())
  {
    OpenPreparedRanges(*request);
    return;
  }
  m_rangePreparation.Submit(std::move(request));
  StartRangePreparation();
}

bool CGUIDialogMediaFilter::IsCurrentRangeOpen(const FacetCountRequest& request) const
{
  if (request.cancelled.load() || g_application.IsStopping() || IsDialogRunning() ||
      IsWindowClosing() || !m_filter || !m_dbUrl || !request.editToken ||
      m_filterEditToken != request.editToken || m_mediaType != request.mediaType ||
      m_dbUrl->ToString() != request.path)
    return false;
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  auto window = request.window.lock();
  auto owner = std::dynamic_pointer_cast<CGUIMediaWindow>(request.filterOwner.lock());
  std::string draft;
  return window.get() == this && manager.IsWindowRegistered(window) && owner &&
         manager.IsWindowRegistered(owner) && owner->GetID() == m_filterOwnerId &&
         manager.GetActiveWindow() == m_filterOwnerId &&
         manager.GetActiveWindowOrDialog() == (m_filterOwnerId & WINDOW_ID_MASK) &&
         owner->OwnsAdvancedFilterEdit(request.editToken) &&
         m_filter->SaveAsJson(draft) && draft == request.draft;
}

void CGUIDialogMediaFilter::StartRangePreparation()
{
  auto request = m_rangePreparation.Start();
  if (!request)
    return;
  if (!IsCurrentRangeOpen(*request))
  {
    m_rangePreparation.Complete(request->token);
    return;
  }
  auto jobs = CServiceBroker::GetJobManager();
  auto* manager = &CServiceBroker::GetGUI()->GetWindowManager();
  const int id = GetID();
  if (!jobs || !jobs->AddJob(new CLambdaJob([request, manager, id]
      {
        for (const auto& entry : request->fields)
        {
          if (request->cancelled.load())
            break;
          const auto field = entry.second;
          try
          {
            std::array<int, 3> range{};
            const auto query = [&request](const std::string& table, const std::string& column,
                                         int& low, int& high, const CDatabase::Filter& filter)
            {
              return QueryRangeSnapshot(request->path, request->mediaType, table, column,
                                        low, high, filter);
            };
            if (ResolveIntegerRange(request->mediaType, field, range[0], range[1], range[2], query))
              request->ranges.emplace(field, range);
          }
          catch (...)
          {
            CLog::Log(LOGERROR, "Media filter range preparation failed");
          }
        }
        CGUIMessage ready(GUI_MSG_MEDIA_FILTER_RANGES_READY, id, 0, 0, 0, request->token);
        manager->SendThreadMessage(ready, id);
      }), nullptr, CJob::PRIORITY_DEDICATED))
  {
    // No synchronous fallback: open with static controls and preserve rules for
    // unavailable dynamic ranges, if the original open is still authoritative.
    if (auto failed = m_rangePreparation.Complete(request->token))
      OpenPreparedRanges(*failed);
  }
}

void CGUIDialogMediaFilter::CompleteRangePreparation(const CGUIMessage& message)
{
  if (auto request = m_rangePreparation.Complete(message.GetItem()))
    OpenPreparedRanges(*request);
  StartRangePreparation();
}

void CGUIDialogMediaFilter::OpenPreparedRanges(const FacetCountRequest& request)
{
  if (!IsCurrentRangeOpen(request))
    return;
  m_preparedRanges = request.ranges;
  Open();
}

void CGUIDialogMediaFilter::OnWindowLoaded()
{
  CGUIDialogSettingsManualBase::OnWindowLoaded();

  // we don't need the cancel button so let's hide it
  SET_CONTROL_HIDDEN(CONTROL_CANCEL_BUTTON);
}

void CGUIDialogMediaFilter::OnInitWindow()
{
  CGUIDialogSettingsManualBase::OnInitWindow();

  UpdateControls();
}

void CGUIDialogMediaFilter::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  CGUIDialogSettingsManualBase::OnSettingChanged(setting);

  std::map<std::string, Filter>::iterator it = m_filters.find(setting->GetId());
  if (it == m_filters.end())
    return;

  bool remove = false;
  Filter& filter = it->second;

  if (filter.controlType == "edit")
  {
    std::string value = setting->ToString();
    if (!value.empty())
    {
      if (filter.rule == NULL)
        filter.rule = AddRule(filter.field, filter.ruleOperator);
      filter.rule->m_parameter.clear();
      filter.rule->m_parameter.push_back(value);
    }
    else
      remove = true;
  }
  else if (filter.controlType == "toggle")
  {
    int choice = std::static_pointer_cast<const CSettingInt>(setting)->GetValue();
    if (choice > CHECK_ALL)
    {
      const CDatabaseQueryRule::SearchOperator ruleOperator =
          choice == CHECK_YES ? OPERATOR_TRUE : OPERATOR_FALSE;
      if (filter.rule == NULL)
        filter.rule = AddRule(filter.field, ruleOperator);
      else
        filter.rule->m_operator = ruleOperator;
    }
    else
      remove = true;
  }
  else if (filter.controlType == "list")
  {
    std::vector<CVariant> values = CSettingUtils::GetList(std::static_pointer_cast<const CSettingList>(setting));
    if (!values.empty())
    {
      if (filter.rule == NULL)
        filter.rule = AddRule(filter.field, filter.ruleOperator);

      filter.rule->m_parameter.clear();
      for (const auto& itValue : values)
        filter.rule->m_parameter.push_back(itValue.asString());
    }
    else
      remove = true;
  }
  else if (filter.controlType == "range")
  {
    const std::shared_ptr<const CSettingList> settingList = std::static_pointer_cast<const CSettingList>(setting);
    std::vector<CVariant> values = CSettingUtils::GetList(settingList);
    if (values.size() != 2)
      return;

    std::string strValueLower, strValueUpper;

    SettingConstPtr definition = settingList->GetDefinition();
    if (definition->GetType() == SettingType::Integer)
    {
      const std::shared_ptr<const CSettingInt> definitionInt = std::static_pointer_cast<const CSettingInt>(definition);
      int valueLower = static_cast<int>(values.at(0).asInteger());
      int valueUpper = static_cast<int>(values.at(1).asInteger());

      if (valueLower > definitionInt->GetMinimum() ||
          valueUpper < definitionInt->GetMaximum())
      {
        if (filter.controlFormat == "date")
        {
          strValueLower = CDateTime(static_cast<time_t>(valueLower)).GetAsDBDate();
          strValueUpper = CDateTime(static_cast<time_t>(valueUpper)).GetAsDBDate();
        }
        else
        {
          strValueLower = values.at(0).asString();
          strValueUpper = values.at(1).asString();
        }
      }
    }
    else if (definition->GetType() == SettingType::Number)
    {
      const std::shared_ptr<const CSettingNumber> definitionNumber = std::static_pointer_cast<const CSettingNumber>(definition);
      float valueLower = values.at(0).asFloat();
      float valueUpper = values.at(1).asFloat();

      if (static_cast<double>(valueLower) > definitionNumber->GetMinimum() ||
          static_cast<double>(valueUpper) < definitionNumber->GetMaximum())
      {
        strValueLower = values.at(0).asString();
        strValueUpper = values.at(1).asString();
      }
    }
    else
      return;

    if (!strValueLower.empty() && !strValueUpper.empty())
    {
      // prepare the filter rule
      if (filter.rule == NULL)
        filter.rule = AddRule(filter.field, filter.ruleOperator);
      filter.rule->m_parameter.clear();

      filter.rule->m_parameter.push_back(strValueLower);
      filter.rule->m_parameter.push_back(strValueUpper);
    }
    else
      remove = true;
  }
  else
    return;

  // we need to remove the existing rule for the title
  if (remove && filter.rule != NULL)
  {
    DeleteRule(filter.field);
    filter.rule = NULL;
  }

  m_facetCounts.Invalidate();
  m_facetPicker.Invalidate();
  CGUIMessage msg(GUI_MSG_REFRESH_LIST, GetID(), 0);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg, WINDOW_DIALOG_MEDIA_FILTER);
}

void CGUIDialogMediaFilter::SetupView()
{
  CGUIDialogSettingsManualBase::SetupView();

  // set the heading label based on the media type
  uint32_t localizedMediaId = 0;
  if (m_mediaType == "movies")
    localizedMediaId = 20342;
  else if (m_mediaType == "tvshows")
    localizedMediaId = 20343;
  else if (m_mediaType == "episodes")
    localizedMediaId = 20360;
  else if (m_mediaType == "musicvideos")
    localizedMediaId = 20389;
  else if (m_mediaType == "artists")
    localizedMediaId = 133;
  else if (m_mediaType == "albums")
    localizedMediaId = 132;
  else if (m_mediaType == "songs")
    localizedMediaId = 134;

  // set the heading
  SET_CONTROL_LABEL(
      CONTROL_HEADING,
      StringUtils::Format(
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(1275),
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(localizedMediaId)));

  SET_CONTROL_LABEL(CONTROL_OKAY_BUTTON, 186);
  SET_CONTROL_LABEL(CONTROL_CLEAR_BUTTON, 192);
}

void CGUIDialogMediaFilter::InitializeSettings()
{
  CGUIDialogSettingsManualBase::InitializeSettings();

  if (!m_filter)
    return;

  Reset(true);

  int handledRules = 0;

  const std::shared_ptr<CSettingCategory> category = AddCategory("filter", -1);
  if (category == NULL)
  {
    CLog::Log(LOGERROR, "CGUIDialogMediaFilter: unable to setup filters");
    return;
  }

  const std::shared_ptr<CSettingGroup> group = AddGroup(category);
  if (group == NULL)
  {
    CLog::Log(LOGERROR, "CGUIDialogMediaFilter: unable to setup filters");
    return;
  }

  for (const Filter& f : filterList)
  {
    if (f.mediaType != m_mediaType)
      continue;

    Filter filter = f;

    // check the smartplaylist if it contains a matching rule
    for (const auto& rule : m_filter->m_ruleCombination.GetRules())
    {
      if (rule->m_field == static_cast<int>(filter.field))
      {
        filter.rule = static_cast<PLAYLIST::CSmartPlaylistRule*>(rule.get());
        handledRules++;
        break;
      }
    }

    std::string settingId =
        StringUtils::Format("filter.{}.{}", filter.mediaType, static_cast<int>(filter.field));
    if (filter.controlType == "edit")
    {
      CVariant data;
      if (filter.rule != NULL && filter.rule->m_parameter.size() == 1)
        data = filter.rule->m_parameter.at(0);

      if (filter.settingType == SettingType::String)
        filter.setting = AddEdit(group, settingId, filter.label, SettingLevel::Basic, data.asString(), true, false, filter.label, true);
      else if (filter.settingType == SettingType::Integer)
        filter.setting = AddEdit(group, settingId, filter.label, SettingLevel::Basic, static_cast<int>(data.asInteger()), 0, 1, 0, false,  static_cast<int>(filter.label), true);
      else if (filter.settingType == SettingType::Number)
        filter.setting = AddEdit(group, settingId, filter.label, SettingLevel::Basic, data.asFloat(), 0.0f, 1.0f, 0.0f, false, filter.label, true);
    }
    else if (filter.controlType == "toggle")
    {
      int value = CHECK_ALL;
      if (filter.rule != NULL)
        value = filter.rule->m_operator == OPERATOR_TRUE ? CHECK_YES : CHECK_NO;

      TranslatableIntegerSettingOptions entries;
      entries.emplace_back(CHECK_LABEL_ALL, CHECK_ALL);
      entries.emplace_back(CHECK_LABEL_NO, CHECK_NO);
      entries.emplace_back(CHECK_LABEL_YES, CHECK_YES);

      filter.setting = AddSpinner(group, settingId, filter.label, SettingLevel::Basic, value, entries, true);
    }
    else if (filter.controlType == "list")
    {
      std::vector<std::string> values;
      if (filter.rule != NULL && !filter.rule->m_parameter.empty())
      {
        values = StringUtils::Split(filter.rule->GetParameter(), DATABASEQUERY_RULE_VALUE_SEPARATOR);
        if (values.size() == 1 && values.at(0).empty())
          values.erase(values.begin());
      }

      filter.setting = AddList(
          group, settingId, filter.label, SettingLevel::Basic, values,
          [this](const std::shared_ptr<const CSetting>& setting,
                 std::vector<StringSettingOption>& list, std::string& current)
          { GetStringListOptions(setting, list, current); },
          filter.label);
      if (filter.setting)
        std::static_pointer_cast<CSettingControlList>(filter.setting->GetControl())
            ->SetDeferredOptions(true);
    }
    else if (filter.controlType == "range")
    {
      CVariant valueLower, valueUpper;
      const auto readRule = [&]
      {
        if (!filter.rule)
          return;
        if (filter.rule->m_parameter.size() == 2)
        {
          valueLower = filter.rule->m_parameter.at(0);
          valueUpper = filter.rule->m_parameter.at(1);
        }
        else
        {
          DeleteRule(filter.field);
          filter.rule = nullptr;
          --handledRules;
        }
      };

      if (filter.settingType == SettingType::Integer)
      {
        int min = 0;
        int interval = 0;
        int max = 0;
        if (!ReadPreparedIntegerRange(m_mediaType, filter.field, m_preparedRanges,
                                      min, interval, max))
        {
          CLog::Log(LOGWARNING, "Media filter range unavailable for field {}",
                    static_cast<int>(filter.field));
          // No fabricated range and no mutation of the existing rule on query failure.
          continue;
        }
        readRule();

        // don't create the filter if there's no real range
        if (min == max)
          continue;

        int iValueLower = valueLower.isNull() ? min : static_cast<int>(valueLower.asInteger());
        int iValueUpper = valueUpper.isNull() ? max : static_cast<int>(valueUpper.asInteger());

        if (filter.controlFormat == "integer")
          filter.setting = AddRange(group, settingId, filter.label, SettingLevel::Basic, iValueLower, iValueUpper, min, interval, max, -1, 21469, true);
        else if (filter.controlFormat == "percentage")
          filter.setting = AddPercentageRange(group, settingId, filter.label, SettingLevel::Basic, iValueLower, iValueUpper, -1, 1, 21469, true);
        else if (filter.controlFormat == "date")
          filter.setting = AddDateRange(group, settingId, filter.label, SettingLevel::Basic, iValueLower, iValueUpper, min, interval, max, -1, 21469, true);
        else if (filter.controlFormat == "time")
          filter.setting = AddTimeRange(group, settingId, filter.label, SettingLevel::Basic, iValueLower, iValueUpper, min, interval, max, -1, 21469, true);
      }
      else if (filter.settingType == SettingType::Number)
      {
        float min = 0;
        float interval = 0;
        float max = 0;
        if (!GetRange(filter, min, interval, max))
        {
          CLog::Log(LOGWARNING, "Media filter range unavailable for field {}",
                    static_cast<int>(filter.field));
          // No fabricated range and no mutation of the existing rule on query failure.
          continue;
        }
        readRule();

        // don't create the filter if there's no real range
        if (min == max)
          continue;

        float fValueLower = valueLower.isNull() ? min : valueLower.asFloat();
        float fValueUpper = valueUpper.isNull() ? max : valueUpper.asFloat();

        filter.setting = AddRange(group, settingId, filter.label, SettingLevel::Basic, fValueLower, fValueUpper, min, interval, max, -1, 21469, true);
      }
    }
    else
    {
      if (filter.rule != NULL)
        handledRules--;

      CLog::Log(LOGWARNING,
                "CGUIDialogMediaFilter: filter {} of media type {} with unknown control type '{}'",
                static_cast<int>(filter.field), filter.mediaType, filter.controlType);
      continue;
    }

    if (filter.setting == NULL)
    {
      if (filter.rule != NULL)
        handledRules--;

      CLog::Log(LOGWARNING,
                "CGUIDialogMediaFilter: failed to create filter {} of media type {} with control "
                "type '{}'",
                static_cast<int>(filter.field), filter.mediaType, filter.controlType);
      continue;
    }

    m_filters.insert(make_pair(settingId, filter));
  }

  // make sure that no change in capacity size is needed when adding new rules
  // which would copy around the rules and our pointers in the Filter struct
  // wouldn't work anymore
  m_filter->m_ruleCombination.Reserve(
      m_filters.size() + (m_filter->m_ruleCombination.GetRulesAmount() - handledRules));
}

bool CGUIDialogMediaFilter::SetPath(const std::string &path)
{
  if (path.empty() || !m_filter)
  {
    CLog::Log(LOGWARNING, "CGUIDialogMediaFilter::SetPath({}): invalid path or filter", path);
    return false;
  }

  m_facetCounts.Invalidate();
  m_facetPicker.Invalidate();
  delete m_dbUrl;
  m_dbUrl = nullptr;
  bool video = false;
  if (path.starts_with("videodb://"))
  {
    m_dbUrl = new CVideoDbUrl();
    video = true;
  }
  else if (path.starts_with("musicdb://"))
    m_dbUrl = new CMusicDbUrl();
  else
  {
    CLog::Log(
        LOGWARNING,
        "CGUIDialogMediaFilter::SetPath({}): invalid path (neither videodb:// nor musicdb://)",
        path);
    return false;
  }

  if (!m_dbUrl->FromString(path) ||
     (video && m_dbUrl->GetType() != "movies" && m_dbUrl->GetType() != "tvshows" && m_dbUrl->GetType() != "episodes" && m_dbUrl->GetType() != "musicvideos") ||
     (!video && m_dbUrl->GetType() != "artists" && m_dbUrl->GetType() != "albums" && m_dbUrl->GetType() != "songs"))
  {
    CLog::Log(LOGWARNING, "CGUIDialogMediaFilter::SetPath({}): invalid media type", path);
    return false;
  }

  // remove "filter" option
  if (m_dbUrl->HasOption("filter"))
    m_dbUrl->RemoveOption("filter");

  if (video)
    m_mediaType = ((CVideoDbUrl*)m_dbUrl)->GetItemType();
  else
    m_mediaType = m_dbUrl->GetType();

  m_filter->SetType(m_mediaType);
  return true;
}

std::shared_ptr<CGUIDialogMediaFilter::FacetCountRequest>
CGUIDialogMediaFilter::FacetCountPreparation::Start()
{
  if (m_running || !m_pending)
    return {};
  m_running = m_pending;
  return m_running;
}

std::shared_ptr<CGUIDialogMediaFilter::FacetCountRequest>
CGUIDialogMediaFilter::FacetCountPreparation::Complete(const std::shared_ptr<CGUIListItem>& token)
{
  if (!m_running || !token || m_running->token != token)
    return {};
  auto finished = std::move(m_running);
  if (m_pending != finished)
    return {};
  m_pending.reset();
  return finished;
}

bool CGUIDialogMediaFilter::FacetCountPreparation::Matches(const FacetCountRequest& request) const
{
  return m_pending && m_pending->draft == request.draft && m_pending->path == request.path &&
         m_pending->mediaType == request.mediaType && m_pending->fields == request.fields &&
         m_pending->pickerControl == request.pickerControl &&
         m_pending->focusControl == request.focusControl &&
         m_pending->window.lock() == request.window.lock();
}

void CGUIDialogMediaFilter::UpdateControls()
{
  if (!m_filter || !m_dbUrl || !IsDialogRunning() || IsWindowClosing() ||
      g_application.IsStopping())
  {
    m_facetCounts.Invalidate();
    return;
  }
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  auto window = manager.GetWindowShared(GetID());
  if (window.get() != this)
    return;
  auto request = std::make_shared<FacetCountRequest>();
  request->window = window;
  request->token = std::make_shared<CFileItem>();
  request->path = m_dbUrl->ToString();
  request->mediaType = m_mediaType;
  if (!m_filter->SaveAsJson(request->draft))
  {
    m_facetCounts.Invalidate();
    return;
  }
  for (const auto& [id, filter] : m_filters)
  {
    if (filter.controlType == "list")
      request->fields.emplace(id, filter.field);
  }
  if (request->fields.empty())
  {
    m_facetCounts.Invalidate();
    return;
  }
  if (!m_facetCounts.Matches(*request))
    m_facetCounts.Submit(std::move(request));
  StartFacetCountPreparation();
}

void CGUIDialogMediaFilter::StartFacetCountPreparation()
{
  if (g_application.IsStopping() || !IsDialogRunning() || IsWindowClosing())
  {
    m_facetCounts.Invalidate();
    return;
  }
  auto request = m_facetCounts.Start();
  if (!request)
    return;
  auto jobs = CServiceBroker::GetJobManager();
  auto* manager = &CServiceBroker::GetGUI()->GetWindowManager();
  const int id = GetID();
  if (!jobs || !jobs->AddJob(new CLambdaJob([request, manager, id]
      {
        for (const auto& [key, field] : request->fields)
        {
          if (request->cancelled.load())
            break;
          try
          {
            PLAYLIST::CSmartPlaylist draft;
            CFileItemList items;
            if (draft.LoadFromJson(request->draft) &&
                QueryFacetSnapshot(request->path, request->mediaType, draft, field, items, true))
              request->counts.emplace(key, ReadFacetCount(items, field));
          }
          catch (...)
          {
            CLog::Log(LOGERROR, "Media filter facet count preparation failed");
          }
        }
        CGUIMessage ready(GUI_MSG_MEDIA_FILTER_FACET_COUNTS_READY, id, 0, 0, 0, request->token);
        manager->SendThreadMessage(ready, id);
      }), nullptr, CJob::PRIORITY_DEDICATED))
  {
    // Submission failure cannot replace the accepted counts.
    m_facetCounts.Complete(request->token);
  }
}

void CGUIDialogMediaFilter::CompleteFacetCountPreparation(const CGUIMessage& message)
{
  auto request = m_facetCounts.Complete(message.GetItem());
  if (request && !g_application.IsStopping() && IsDialogRunning() && !IsWindowClosing())
  {
    CGUIWindow::ScopedDispatch dispatch(*this);
    auto window = request->window.lock();
    auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
    std::string draft;
    if (window.get() == this && manager.IsWindowRegistered(window) && m_filter && m_dbUrl &&
        request->mediaType == m_mediaType && request->path == m_dbUrl->ToString() &&
        m_filter->SaveAsJson(draft) && request->draft == draft)
      ApplyFacetCounts(request->counts);
  }
  StartFacetCountPreparation();
}

void CGUIDialogMediaFilter::OnClick(const BaseSettingControlPtr& control)
{
  if (!control || !control->GetSetting())
    return;
  const auto& settingId = control->GetSetting()->GetId();
  const auto found = m_filters.find(settingId);
  if (found == m_filters.end() || found->second.controlType != "list")
  {
    m_facetPicker.Invalidate();
    CGUIDialogSettingsManualBase::OnClick(control);
    return;
  }

  if (!m_filter || !m_dbUrl || !IsDialogRunning() || IsWindowClosing() ||
      g_application.IsStopping() || !control->GetControl() ||
      control->GetControl()->IsDisabled())
    return;

  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  auto window = manager.GetWindowShared(GetID());
  if (window.get() != this || manager.GetActiveWindowOrDialog() != GetID())
    return;

  auto request = std::make_shared<FacetCountRequest>();
  request->window = window;
  request->token = std::make_shared<CFileItem>();
  request->path = m_dbUrl->ToString();
  request->mediaType = m_mediaType;
  request->fields.emplace(settingId, found->second.field);
  request->pickerControl = control->GetID();
  request->focusControl = GetFocusedControlID();
  if (!m_filter->SaveAsJson(request->draft))
  {
    m_facetPicker.Invalidate();
    return;
  }
  if (!m_facetPicker.Matches(*request))
    m_facetPicker.Submit(std::move(request));
  StartFacetPickerPreparation();
}

bool CGUIDialogMediaFilter::IsCurrentFacetPicker(const FacetCountRequest& request) const
{
  if (g_application.IsStopping() || !IsDialogRunning() || IsWindowClosing() ||
      !m_filter || !m_dbUrl || request.fields.size() != 1 ||
      request.focusControl != GetFocusedControlID())
    return false;
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  auto window = request.window.lock();
  std::string draft;
  return window.get() == this && manager.IsWindowRegistered(window) &&
         manager.GetActiveWindowOrDialog() == GetID() && request.mediaType == m_mediaType &&
         request.path == m_dbUrl->ToString() && m_filter->SaveAsJson(draft) &&
         request.draft == draft;
}

void CGUIDialogMediaFilter::StartFacetPickerPreparation()
{
  if (g_application.IsStopping() || !IsDialogRunning() || IsWindowClosing())
  {
    m_facetPicker.Invalidate();
    return;
  }
  auto request = m_facetPicker.Start();
  if (!request)
    return;
  if (!IsCurrentFacetPicker(*request))
  {
    m_facetPicker.Complete(request->token);
    return;
  }
  auto jobs = CServiceBroker::GetJobManager();
  auto* manager = &CServiceBroker::GetGUI()->GetWindowManager();
  const int id = GetID();
  if (!jobs || !jobs->AddJob(new CLambdaJob([request, manager, id]
      {
        try
        {
          if (!request->cancelled.load())
          {
            const auto& [key, field] = *request->fields.begin();
            PLAYLIST::CSmartPlaylist draft;
            CFileItemList items;
            if (draft.LoadFromJson(request->draft) &&
                QueryFacetSnapshot(request->path, request->mediaType, draft, field, items, false) &&
                !request->cancelled.load())
              request->options.emplace(key, ReadFacetOptions(items));
          }
        }
        catch (...)
        {
          CLog::Log(LOGERROR, "Media filter facet picker preparation failed");
        }
        CGUIMessage ready(GUI_MSG_MEDIA_FILTER_FACET_PICKER_READY, id, 0, 0, 0,
                          request->token);
        manager->SendThreadMessage(ready, id);
      }), nullptr, CJob::PRIORITY_DEDICATED))
  {
    m_facetPicker.Complete(request->token);
    CLog::Log(LOGWARNING, "Unable to queue media filter facet picker preparation");
  }
}

bool CGUIDialogMediaFilter::AcceptFacetPickerOptions(Filter& filter,
                                                    const FacetCountRequest& request,
                                                    const std::string& settingId)
{
  const auto field = request.fields.find(settingId);
  const auto prepared = request.options.find(settingId);
  if (request.cancelled.load() || field == request.fields.end() ||
      field->second != filter.field || prepared == request.options.end())
    return false;
  filter.facetOptions = prepared->second;
  return true;
}

void CGUIDialogMediaFilter::CompleteFacetPickerPreparation(const CGUIMessage& message)
{
  auto request = m_facetPicker.Complete(message.GetItem());
  if (request && IsCurrentFacetPicker(*request))
  {
    CGUIWindow::ScopedDispatch dispatch(*this);
    const auto& settingId = request->fields.begin()->first;
    auto found = m_filters.find(settingId);
    auto control = GetSettingControl(request->pickerControl);
    if (found != m_filters.end() && found->second.controlType == "list" && control &&
        control->GetSetting() == found->second.setting && control->GetControl() &&
        !control->GetControl()->IsDisabled())
    {
      if (AcceptFacetPickerOptions(found->second, *request, settingId))
      {
        // The options filler is now a cache-only publication of this accepted result.
        // Refresh the setting's dynamic cache before the existing picker reads it.
        auto setting = std::static_pointer_cast<CSettingList>(control->GetSetting());
        auto definition = std::static_pointer_cast<CSettingString>(setting->GetDefinition());
        definition->UpdateDynamicOptions();
        if (IsCurrentFacetPicker(*request) && GetSettingControl(request->pickerControl) == control)
          CGUIDialogSettingsManualBase::OnClick(control);
      }
      else
        CLog::Log(LOGWARNING, "Media filter facet picker query failed for {}", settingId);
    }
  }
  StartFacetPickerPreparation();
}

void CGUIDialogMediaFilter::ApplyFacetCounts(const std::map<std::string, int>& counts)
{
  for (const auto& itFilter : m_filters)
  {
    if (itFilter.second.controlType != "list")
      continue;

    const auto found = counts.find(itFilter.first);
    if (found == counts.end())
      continue;
    const int size = found->second;
    // A failed query has no authority to replace the previous label or availability.
    if (size < 0)
      continue;

    std::string label =
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(itFilter.second.label);
    if (!itFilter.second.setting)
      continue;
    BaseSettingControlPtr control = GetSettingControl(itFilter.second.setting->GetId());
    if (control == NULL)
      continue;

    // Persist availability in the setting as well as the control, so ordinary
    // display updates cannot re-enable a count-disabled deferred picker.
    const bool available = size > 0 &&
                           (size != 1 || itFilter.second.field == Field::SET ||
                            itFilter.second.field == Field::TAG);
    itFilter.second.setting->SetEnabled(available);
    if (!available)
      CONTROL_DISABLE(control->GetID());
    else
    {
      CONTROL_ENABLE(control->GetID());
      label = StringUtils::Format(
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(21470), label, size);
    }
    SET_CONTROL_LABEL(control->GetID(), label);
  }
}

void CGUIDialogMediaFilter::TriggerFilter() const
{
  if (!m_filter)
    return;

  std::string json;
  if (!m_filterEditToken || !m_filter->SaveAsJson(json))
    return;
  CGUIMessage message(GUI_MSG_MEDIA_WINDOW_ADVANCED_FILTER_EDIT, GetID(), 0, 0, 0,
                      m_filterEditToken);
  message.SetStringParam(json);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(message, m_filterOwnerId);
}

void CGUIDialogMediaFilter::Reset(bool filtersOnly /* = false */)
{
  m_facetCounts.Invalidate();
  m_facetPicker.Invalidate();
  if (!filtersOnly)
  {
    m_rangePreparation.Invalidate();
    m_preparedRanges.clear();
    delete m_dbUrl;
    m_dbUrl = NULL;
  }

  m_filters.clear();
  if (!filtersOnly)
  {
    m_filter.reset();
    m_filterEditToken.reset();
    m_filterOwnerId = 0;
  }
}

bool CGUIDialogMediaFilter::QueryFacetItems(const Filter& filter,
                                           CFileItemList& selectItems,
                                           bool countOnly)
{
  if (!m_filter || !m_dbUrl)
    return false;

  return QueryFacetSnapshot(m_dbUrl->ToString(), m_mediaType, *m_filter, filter.field,
                            selectItems, countOnly);
}

bool CGUIDialogMediaFilter::QueryFacetSnapshot(const std::string& path,
                                              const std::string& mediaType,
                                              const PLAYLIST::CSmartPlaylist& draft,
                                              Field field,
                                              CFileItemList& selectItems,
                                              bool countOnly)
{
  // remove the rule for the field of the filter we want to retrieve items for
  PLAYLIST::CSmartPlaylist tmpFilter = draft;

  auto it = std::ranges::find_if(tmpFilter.m_ruleCombination.GetRules(), [field](const auto& rule)
                                 { return static_cast<int>(field) == rule->m_field; });
  if (it != tmpFilter.m_ruleCombination.GetRules().cend())
    tmpFilter.m_ruleCombination.RemoveRule(*it);

  if (mediaType == "movies" || mediaType == "tvshows" || mediaType == "episodes" || mediaType == "musicvideos")
  {
    CVideoDatabase videodb;
    if (!videodb.Open())
      return false;

    std::set<std::string, std::less<>> playlists;
    CDatabase::Filter dbfilter;
    dbfilter.where = tmpFilter.GetWhereClause(videodb, playlists);

    VideoDbContentType type = VideoDbContentType::MOVIES;
    if (mediaType == "tvshows")
      type = VideoDbContentType::TVSHOWS;
    else if (mediaType == "episodes")
      type = VideoDbContentType::EPISODES;
    else if (mediaType == "musicvideos")
      type = VideoDbContentType::MUSICVIDEOS;

    if (field == Field::GENRE)
      return videodb.GetGenresNav(path, selectItems, type, dbfilter, countOnly);
    else if (field == Field::ACTOR || field == Field::ARTIST)
      return videodb.GetActorsNav(path, selectItems, type, dbfilter, countOnly);
    else if (field == Field::DIRECTOR)
      return videodb.GetDirectorsNav(path, selectItems, type, dbfilter, countOnly);
    else if (field == Field::STUDIO)
      return videodb.GetStudiosNav(path, selectItems, type, dbfilter, countOnly);
    else if (field == Field::ALBUM)
      return videodb.GetMusicVideoAlbumsNav(path, selectItems, -1, dbfilter, countOnly);
    else if (field == Field::TAG)
      return videodb.GetTagsNav(path, selectItems, type, dbfilter, countOnly);
  }
  else if (mediaType == "artists" || mediaType == "albums" || mediaType == "songs")
  {
    CMusicDatabase musicdb;
    if (!musicdb.Open())
      return false;

    std::set<std::string, std::less<>> playlists;
    CDatabase::Filter dbfilter;
    dbfilter.where = tmpFilter.GetWhereClause(musicdb, playlists);

    if (field == Field::GENRE)
      return musicdb.GetGenresNav(path, selectItems, dbfilter, countOnly);
    else if (field == Field::ARTIST || field == Field::ALBUM_ARTIST)
      return musicdb.GetArtistsNav(path, selectItems, SortDescription(),
                                 mediaType == "albums", -1, -1, -1, dbfilter, countOnly);
    else if (field == Field::ALBUM)
      return musicdb.GetAlbumsNav(path, selectItems, SortDescription(), -1, -1,
                                 dbfilter, countOnly);
    else if (field == Field::ALBUM_TYPE)
      return musicdb.GetAlbumTypesNav(path, selectItems, dbfilter, countOnly);
    else if (field == Field::MUSIC_LABEL)
      return musicdb.GetMusicLabelsNav(path, selectItems, dbfilter, countOnly);
    else if (field == Field::SOURCE)
      return musicdb.GetSourcesNav(path, selectItems, dbfilter, countOnly);
  }

  return false;
}

int CGUIDialogMediaFilter::ReadFacetCount(const CFileItemList& items, Field field)
{
  const int size = items.Size();
  if (size == 0)
    return 0;

  if (size == 1 && items.Get(0)->HasProperty("total"))
  {
    const auto& total = items.Get(0)->GetProperty("total");
    if (total.isInteger() && !(total.isSignedInteger() && total.asInteger() < 0) &&
        total.asUnsignedInteger() <= static_cast<unsigned int>(std::numeric_limits<int>::max()))
      return static_cast<int>(total.asUnsignedInteger());
  }
  CLog::Log(LOGWARNING, "Invalid media filter facet count for field {}",
            static_cast<int>(field));
  return -1;
}

int CGUIDialogMediaFilter::GetItems(const Filter& filter,
                                   std::vector<std::string>& items,
                                   bool countOnly)
{
  CFileItemList selectItems;
  if (!QueryFacetItems(filter, selectItems, countOnly))
  {
    CLog::Log(LOGWARNING, "Media filter facet query failed for field {}",
              static_cast<int>(filter.field));
    return -1;
  }

  if (countOnly)
    return ReadFacetCount(selectItems, filter.field);
  // Only replace the caller's options after successful acquisition, including empty success.
  items = ReadFacetOptions(selectItems);
  return static_cast<int>(items.size());
}

std::vector<std::string> CGUIDialogMediaFilter::ReadFacetOptions(CFileItemList& items)
{
  const int size = items.Size();
  if (size > 0)
    items.Sort(SortBy::LABEL, SortOrder::ASCENDING);
  std::vector<std::string> prepared;
  prepared.reserve(size);
  for (int index = 0; index < size; ++index)
    prepared.push_back(items.Get(index)->GetLabel());
  return prepared;
}

void CGUIDialogMediaFilter::GetFacetOptions(Filter& filter, std::vector<std::string>& items)
{
  if (GetItems(filter, filter.facetOptions) >= 0)
  {
    items = filter.facetOptions;
    return;
  }

  // Keep the last successful options for this dialog lifetime. On failure, also retain
  // selected values which may not be present in that snapshot, rather than dropping rules.
  items = filter.facetOptions;
  if (filter.rule && !filter.rule->m_parameter.empty())
  {
    for (const auto& value : StringUtils::Split(filter.rule->GetParameter(),
                                                DATABASEQUERY_RULE_VALUE_SEPARATOR))
    {
      if (!value.empty() && std::ranges::find(items, value) == items.end())
        items.push_back(value);
    }
  }
}

PLAYLIST::CSmartPlaylistRule* CGUIDialogMediaFilter::AddRule(
    Field field, CDatabaseQueryRule::SearchOperator ruleOperator /* = OPERATOR_CONTAINS */)
{
  const auto rule{std::make_shared<PLAYLIST::CSmartPlaylistRule>()};
  rule->m_field = static_cast<int>(field);
  rule->m_operator = ruleOperator;

  m_filter->m_ruleCombination.AddRule(rule);
  return static_cast<PLAYLIST::CSmartPlaylistRule*>(
      m_filter->m_ruleCombination.GetRules().back().get());
}

void CGUIDialogMediaFilter::DeleteRule(Field field)
{
  for (const auto& rule : m_filter->m_ruleCombination.GetRules())
  {
    if (rule->m_field == static_cast<int>(field))
    {
      m_filter->m_ruleCombination.RemoveRule(rule);
      break;
    }
  }
}

void CGUIDialogMediaFilter::GetStringListOptions(const SettingConstPtr& setting,
                                                 std::vector<StringSettingOption>& list,
                                                 std::string& /*current*/)
{
  if (!setting)
    return;

  auto itFilter = m_filters.find(setting->GetId());
  if (itFilter == m_filters.end())
    return;

  // Never query here: settings updates can call the filler while drawing controls.
  // Only the explicit picker completion can replace this accepted option snapshot.
  for (const auto& item : itFilter->second.facetOptions)
    list.emplace_back(item, item);
}

bool CGUIDialogMediaFilter::IsDynamicRange(Field field)
{
  return field == Field::YEAR || field == Field::AIR_DATE || field == Field::TIME ||
         field == Field::PLAYCOUNT;
}

bool CGUIDialogMediaFilter::ReadPreparedIntegerRange(const std::string& mediaType,
                                                      Field field,
                                                      const IntegerRanges& ranges,
                                                      int& min, int& interval, int& max)
{
  if (!IsDynamicRange(field))
    return ResolveIntegerRange(mediaType, field, min, interval, max, {});
  const auto it = ranges.find(field);
  if (it == ranges.end() || it->second[0] > it->second[2] || it->second[1] <= 0)
    return false;
  min = it->second[0];
  interval = it->second[1];
  max = it->second[2];
  return true;
}

bool CGUIDialogMediaFilter::ResolveIntegerRange(const std::string& mediaType, Field field,
                                                 int& min, int& interval, int& max,
                                                 const RangeQuery& query)
{
  if (IsDynamicRange(field) && !query)
    return false;
  int lower = 0;
  int upper = 0;
  int step = 1;
  bool success = false;
  if (field == Field::USER_RATING &&
      (mediaType == "movies" || mediaType == "tvshows" || mediaType == "episodes" ||
       mediaType == "musicvideos" || mediaType == "albums" || mediaType == "songs"))
  {
    upper = 10;
    success = true;
  }
  else if (field == Field::YEAR)
  {
    if (mediaType == "movies" || mediaType == "tvshows" || mediaType == "musicvideos")
    {
      std::string table;
      std::string year;
      if (mediaType == "movies")
      {
        table = "movie_view";
        year = DatabaseUtils::GetField(Field::YEAR, MediaTypeMovie, DatabaseQueryPart::WHERE);
      }
      else if (mediaType == "tvshows")
      {
        table = "tvshow_view";
        year = StringUtils::Format(
            "strftime(\"%%Y\", {})",
            DatabaseUtils::GetField(Field::YEAR, MediaTypeTvShow, DatabaseQueryPart::WHERE));
      }
      else
      {
        table = "musicvideo_view";
        year = DatabaseUtils::GetField(Field::YEAR, MediaTypeMusicVideo, DatabaseQueryPart::WHERE);
      }

      CDatabase::Filter minMaxFilter;
      minMaxFilter.where = year + " > 0";
      success = query(table, year, lower, upper, minMaxFilter);
    }
    else if (mediaType == "albums" || mediaType == "songs")
    {
      const std::string table = mediaType == "albums" ? "albumview" : "songview";
      CDatabase::Filter minMaxFilter;
      minMaxFilter.where = DatabaseUtils::GetField(Field::YEAR, CMediaTypes::FromString(mediaType),
                                                  DatabaseQueryPart::WHERE) + " > 0";
      success = query(table,
                          DatabaseUtils::GetField(Field::YEAR, CMediaTypes::FromString(mediaType),
                                                  DatabaseQueryPart::SELECT),
                          lower, upper, minMaxFilter);
    }
  }
  else if (field == Field::AIR_DATE && mediaType == "episodes")
  {
    const std::string name = DatabaseUtils::GetField(
        Field::AIR_DATE, CMediaTypes::FromString(mediaType), DatabaseQueryPart::SELECT);
    const std::string expression = StringUtils::Format("CAST(strftime(\"%%s\", {}) AS INTEGER)", name);
    success = query("episode_view", expression, lower, upper, {});
    step = 60 * 60 * 24 * 7; // 1 week
  }
  else if (field == Field::TIME && mediaType == "songs")
  {
    success = query("songview", "iDuration", lower, upper, {});
    step = 10;
  }
  else if (field == Field::PLAYCOUNT && mediaType == "songs")
    success = query("songview", "iTimesPlayed", lower, upper, {});

  if (!success || lower > upper)
    return false;
  min = lower;
  interval = step;
  max = upper;
  return true;
}

bool CGUIDialogMediaFilter::GetRange(const Filter& filter, float& min, float& interval, float& max)
{
  if (filter.field != Field::RATING ||
      !(m_mediaType == "movies" || m_mediaType == "tvshows" || m_mediaType == "episodes" ||
        m_mediaType == "musicvideos" || m_mediaType == "albums" || m_mediaType == "songs"))
    return false;

  min = 0.0f;
  interval = 0.1f;
  max = 10.0f;
  return true;
}

bool CGUIDialogMediaFilter::QueryRangeSnapshot(const std::string& path,
                                     const std::string& mediaType,
                                     const std::string& table,
                                     const std::string& field,
                                     int& min,
                                     int& max,
                                     const CDatabase::Filter& filter)
{
  if (path.empty() || table.empty() || field.empty())
    return false;

  std::unique_ptr<CDatabase> db;
  std::unique_ptr<CDbUrl> dbUrl;
  if (mediaType == "movies" || mediaType == "tvshows" || mediaType == "episodes" ||
      mediaType == "musicvideos")
  {
    auto videoDb = std::make_unique<CVideoDatabase>();
    if (!videoDb->Open())
      return false;
    db = std::move(videoDb);
    dbUrl = std::make_unique<CVideoDbUrl>();
  }
  else if (mediaType == "artists" || mediaType == "albums" || mediaType == "songs")
  {
    auto musicDb = std::make_unique<CMusicDatabase>();
    if (!musicDb->Open())
      return false;
    db = std::move(musicDb);
    dbUrl = std::make_unique<CMusicDbUrl>();
  }

  if (!db || !db->IsOpen() || !dbUrl)
    return false;

  CDatabase::Filter extFilter = filter;
  std::string suffix;
  if (!db->BuildSQL(path, "", extFilter, suffix, *dbUrl))
    return false;

  return db->GetIntegerRange(table, db->PrepareSQL(field), suffix, min, max);
}
