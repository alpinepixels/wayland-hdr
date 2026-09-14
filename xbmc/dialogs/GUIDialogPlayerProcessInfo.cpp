/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogPlayerProcessInfo.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "guilib/GUIMessage.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace
{
constexpr int CONTROL_VIDEO_SOURCE{5561};
constexpr int CONTROL_VIDEO_OUTPUT{5562};
constexpr int CONTROL_AUDIO_SOURCE{5563};
constexpr int CONTROL_AUDIO_OUTPUT{5564};

std::uint64_t AddFingerprint(std::uint64_t result, std::uint64_t value)
{
  for (unsigned int i = 0; i < sizeof(value); ++i)
  {
    result ^= value & 0xff;
    result *= 1099511628211ULL;
    value >>= 8;
  }
  return result;
}

std::uint64_t AddFingerprint(std::uint64_t result, const std::string& value)
{
  result = AddFingerprint(result, value.size());
  for (const unsigned char character : value)
    result = AddFingerprint(result, character);
  return result;
}

std::string VideoRowValue(const PlayerInfoVideoRow& row)
{
  switch (row.state)
  {
    case PlayerInfoVideoValueState::VALUE:
      return row.value;
    case PlayerInfoVideoValueState::PRESENT:
      return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(39237);
    case PlayerInfoVideoValueState::ACTIVE:
      return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(19074);
    case PlayerInfoVideoValueState::DISABLED:
      return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(1223);
    case PlayerInfoVideoValueState::NOT_REQUIRED:
      return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(39238);
  }
  return {};
}

std::uint64_t FingerprintRows(const std::vector<PlayerInfoVideoRow>& rows)
{
  std::uint64_t result{1469598103934665603ULL};
  result = AddFingerprint(result, rows.size());
  for (const auto& row : rows)
  {
    result = AddFingerprint(result, static_cast<std::uint64_t>(row.field));
    result = AddFingerprint(result, static_cast<std::uint64_t>(row.state));
    result = AddFingerprint(result, VideoRowValue(row));
  }
  return result;
}

std::uint64_t FingerprintRows(const std::vector<PlayerInfoAudioRow>& rows)
{
  std::uint64_t result{1469598103934665603ULL};
  result = AddFingerprint(result, rows.size());
  for (const auto& row : rows)
  {
    result = AddFingerprint(result, static_cast<std::uint64_t>(row.field));
    result = AddFingerprint(result, row.value);
  }
  return result;
}

std::optional<int> VideoFieldLabel(PlayerInfoVideoField field)
{
  switch (field)
  {
    case PlayerInfoVideoField::FORMAT:
      return 39213;
    case PlayerInfoVideoField::CODEC:
      return 39214;
    case PlayerInfoVideoField::PICTURE:
      return 39215;
    case PlayerInfoVideoField::COLOUR:
      return 737;
    case PlayerInfoVideoField::BIT_DEPTH:
      return 39226;
    case PlayerInfoVideoField::STRUCTURE:
      return 39216;
    case PlayerInfoVideoField::METADATA:
      return 39217;
    case PlayerInfoVideoField::DECODE:
      return 39218;
    case PlayerInfoVideoField::RENDERER:
      return 39219;
    case PlayerInfoVideoField::PROCESSING:
      return 39220;
    case PlayerInfoVideoField::TONE_MAPPING:
      return 39221;
    case PlayerInfoVideoField::VIDEO_OUTPUT:
      return 39222;
    case PlayerInfoVideoField::SCALING:
      return 39223;
    default:
      return std::nullopt;
  }
  return std::nullopt;
}

std::optional<int> AudioFieldLabel(PlayerInfoAudioField field)
{
  switch (field)
  {
    case PlayerInfoAudioField::FORMAT:
      return 39213;
    case PlayerInfoAudioField::PROFILE:
      return 39225;
    case PlayerInfoAudioField::CHANNELS:
      return 14301;
    case PlayerInfoAudioField::SAMPLE_RATE:
      return 613;
    case PlayerInfoAudioField::BIT_DEPTH:
      return 39226;
    case PlayerInfoAudioField::BITRATE:
      return 623;
    case PlayerInfoAudioField::ROUTE:
      return 39227;
    case PlayerInfoAudioField::ENCODED_FORMAT:
      return 39228;
    case PlayerInfoAudioField::SINK_DATA_FORMAT:
      return 39229;
    case PlayerInfoAudioField::SINK_SAMPLE_RATE:
      return 39230;
    case PlayerInfoAudioField::SINK_CHANNELS:
      return 39231;
    case PlayerInfoAudioField::SINK_CHANNEL_LAYOUT:
      return 39232;
    case PlayerInfoAudioField::BACKEND:
      return 39233;
    case PlayerInfoAudioField::DEVICE:
      return 39234;
    case PlayerInfoAudioField::CHANNEL_LAYOUT:
      return 39235;
  }
  return std::nullopt;
}

std::optional<int> FieldLabel(const PlayerInfoVideoRow& row)
{
  return VideoFieldLabel(row.field);
}

std::optional<int> FieldLabel(const PlayerInfoAudioRow& row)
{
  return AudioFieldLabel(row.field);
}

std::string RowValue(const PlayerInfoVideoRow& row)
{
  return VideoRowValue(row);
}

std::string RowValue(const PlayerInfoAudioRow& row)
{
  return row.value;
}

template<typename Row>
void BindRows(CGUIDialogPlayerProcessInfo& dialog,
              int controlId,
              CFileItemList& items,
              const std::vector<Row>& rows)
{
  CGUIMessage reset(GUI_MSG_LABEL_RESET, dialog.GetID(), controlId);
  dialog.OnMessage(reset);
  items.Clear();
  const auto& localize = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  for (const auto& row : rows)
  {
    const auto fieldLabel = FieldLabel(row);
    if (!fieldLabel)
      continue;
    CFileItemPtr item(new CFileItem("", false));
    item->SetLabel(localize.Get(*fieldLabel));
    item->SetLabel2(RowValue(row));
    items.Add(std::move(item));
  }
  CGUIMessage bind(GUI_MSG_LABEL_BIND, dialog.GetID(), controlId, 0, 0, &items);
  dialog.OnMessage(bind);
}
} // unnamed namespace

CGUIDialogPlayerProcessInfo::CGUIDialogPlayerProcessInfo(void)
  : CGUIDialog(WINDOW_DIALOG_PLAYER_PROCESS_INFO, "DialogPlayerProcessInfo.xml")
{
  m_loadType = KEEP_IN_MEMORY;
  m_videoSourceItems = std::make_unique<CFileItemList>();
  m_videoOutputItems = std::make_unique<CFileItemList>();
  m_audioSourceItems = std::make_unique<CFileItemList>();
  m_audioOutputItems = std::make_unique<CFileItemList>();
}

CGUIDialogPlayerProcessInfo::~CGUIDialogPlayerProcessInfo(void) = default;

void CGUIDialogPlayerProcessInfo::OnInitWindow()
{
  ResetPresentationBindingFingerprints();
  CGUIDialog::OnInitWindow();
  SetInvalid();
}

void CGUIDialogPlayerProcessInfo::ResetPresentationBindingFingerprints()
{
  m_videoSourceFingerprint.reset();
  m_videoOutputFingerprint.reset();
  m_audioSourceFingerprint.reset();
  m_audioOutputFingerprint.reset();
}

void CGUIDialogPlayerProcessInfo::DoProcess(unsigned int currentTime,
                                            CDirtyRegionList& dirtyregions)
{
  const auto appPlayer = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  RefreshVideoState(appPlayer ? appPlayer->GetVideoPresentationInfo()
                              : KODI::VIDEO::VideoPresentationInfo{});

  std::optional<KODI::AUDIO::AudioPresentationInfo> audioPresentation;
  if (auto* activeAE = CServiceBroker::GetActiveAE())
  {
    KODI::AUDIO::AudioPresentationInfo info;
    if (activeAE->GetAudioPresentationInfo(info))
      audioPresentation = std::move(info);
  }
  RefreshAudioState(std::move(audioPresentation));

  BindVideoSource();
  BindVideoOutput();
  BindAudioSource();
  BindAudioOutput();

  SetInvalid();
  CGUIDialog::DoProcess(currentTime, dirtyregions);
}

void CGUIDialogPlayerProcessInfo::BindVideoSource()
{
  const auto fingerprint = FingerprintRows(m_videoRefresh.viewModel.normalSource);
  if (m_videoSourceFingerprint && *m_videoSourceFingerprint == fingerprint)
    return;
  BindRows(*this, CONTROL_VIDEO_SOURCE, *m_videoSourceItems, m_videoRefresh.viewModel.normalSource);
  m_videoSourceFingerprint = fingerprint;
}

void CGUIDialogPlayerProcessInfo::BindVideoOutput()
{
  const auto fingerprint = FingerprintRows(m_videoRefresh.viewModel.normalOutput);
  if (m_videoOutputFingerprint && *m_videoOutputFingerprint == fingerprint)
    return;
  BindRows(*this, CONTROL_VIDEO_OUTPUT, *m_videoOutputItems, m_videoRefresh.viewModel.normalOutput);
  m_videoOutputFingerprint = fingerprint;
}

void CGUIDialogPlayerProcessInfo::BindAudioSource()
{
  const auto fingerprint = FingerprintRows(m_audioRefresh.viewModel.normalSource);
  const bool fingerprintChanged =
      !m_audioSourceFingerprint || *m_audioSourceFingerprint != fingerprint;

  if (!fingerprintChanged)
    return;

  BindRows(*this, CONTROL_AUDIO_SOURCE, *m_audioSourceItems, m_audioRefresh.viewModel.normalSource);
  m_audioSourceFingerprint = fingerprint;
}

void CGUIDialogPlayerProcessInfo::BindAudioOutput()
{
  const auto fingerprint = FingerprintRows(m_audioRefresh.viewModel.normalOutput);
  const bool fingerprintChanged =
      !m_audioOutputFingerprint || *m_audioOutputFingerprint != fingerprint;

  if (!fingerprintChanged)
    return;

  BindRows(*this, CONTROL_AUDIO_OUTPUT, *m_audioOutputItems, m_audioRefresh.viewModel.normalOutput);
  m_audioOutputFingerprint = fingerprint;
}

void CGUIDialogPlayerProcessInfo::RefreshVideoState(KODI::VIDEO::VideoPresentationInfo presentation)
{
  PlayerInfoVideoSnapshot snapshot{std::move(presentation)};
  auto viewModel = BuildPlayerInfoVideoViewModel(snapshot);
  m_videoRefresh = {std::move(snapshot), std::move(viewModel)};
}

void CGUIDialogPlayerProcessInfo::RefreshAudioState(
    std::optional<KODI::AUDIO::AudioPresentationInfo> presentation)
{
  PlayerInfoAudioSnapshot snapshot;
  if (presentation)
    snapshot = PlayerInfoAudioSnapshot{std::move(*presentation)};

  auto viewModel = BuildPlayerInfoAudioViewModel(snapshot);

  m_audioRefresh = {std::move(snapshot), std::move(viewModel)};
}

bool CGUIDialogPlayerProcessInfo::OnAction(const CAction& action)
{
  if (action.GetID() == ACTION_PLAYER_PROCESS_INFO)
  {
    Close();
    return true;
  }
  return CGUIDialog::OnAction(action);
}
