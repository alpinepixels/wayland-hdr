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
#include "guilib/GUIComponent.h"
#include "guilib/GUIMessage.h"
#include "guilib/GUIProcessingObservation.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "rendering/GraphicsRenderDeviceInventory.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "utils/GpuTelemetryService.h"
#include "utils/GpuTelemetryStore.h"
#include "utils/GpuTelemetryFormatting.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include <cstdint>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace
{
constexpr auto PRESENTATION_REFRESH_INTERVAL = std::chrono::milliseconds(100);
constexpr auto PRESENTATION_REFRESH_OPPORTUNITY = std::chrono::milliseconds(20);
constexpr int CONTROL_VIDEO_SOURCE{5561};
constexpr int CONTROL_VIDEO_OUTPUT{5562};
constexpr int CONTROL_AUDIO_SOURCE{5563};
constexpr int CONTROL_AUDIO_OUTPUT{5564};
constexpr int CONTROL_VIDEO_TECHNICAL{5565};

// The dialog may observe FEL only after a current, structurally identified P7 FEL frame.
// Do not consume the single capture attempt on an earlier SDR/HDR10/unknown frame.
bool IsConfirmedFel(const KODI::VIDEO::VideoPresentationInfo& presentation)
{
  if (!presentation.IsCurrent())
    return false;

  const auto& source = presentation.source.color;
  return source.classification == KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_7 &&
         source.dolbyVision && source.dolbyVision->profile == 7 &&
         source.dolbyVision->baseLayerPresent && source.dolbyVision->enhancementLayerPresent &&
         source.dolbyVision->residualRequirement ==
             KODI::VIDEO::DolbyVisionResidualRequirement::REQUIRED &&
         source.dynamicMetadata.dolbyVisionRpu.HasUsableDynamicMetadata();
}

KODI::VIDEO::FelCaptureAuthority CaptureAuthority(
    const KODI::VIDEO::VideoPresentationInfo& presentation)
{
  KODI::VIDEO::FelCaptureAuthority authority;
  authority.sourceLifetime = VideoSourceLifetimeIdentity::FromPicture(presentation.identity);
  authority.rendererExecutionGeneration =
      presentation.rendererCapabilities.rendererExecutionGeneration;
  authority.rendererPolicyGeneration = presentation.colorPolicy.rendererGeneration;
  authority.displayGeneration = presentation.colorPolicy.displayGeneration;
  authority.settingsGeneration = presentation.colorPolicy.settingsGeneration;
  if (presentation.targetUse)
    authority.presentationTargetGeneration = presentation.targetUse->targetGeneration.value;
  return authority;
}

bool CaptureAuthorityReady(const KODI::VIDEO::FelCaptureAuthority& authority)
{
  return authority.sourceLifetime.IsValid() && authority.rendererExecutionGeneration != 0 &&
         authority.rendererPolicyGeneration != 0 && authority.displayGeneration != 0 &&
         authority.settingsGeneration != 0;
}

bool CaptureAuthorityMatches(const KODI::VIDEO::VideoPresentationInfo& presentation,
                             const KODI::VIDEO::FelCaptureAuthority& authority)
{
  if (!presentation.IsCurrent())
    return false;

  const auto current = CaptureAuthority(presentation);
  return current.sourceLifetime == authority.sourceLifetime &&
         current.rendererExecutionGeneration == authority.rendererExecutionGeneration &&
         current.rendererPolicyGeneration == authority.rendererPolicyGeneration &&
         current.displayGeneration == authority.displayGeneration &&
         current.settingsGeneration == authority.settingsGeneration &&
         (authority.presentationTargetGeneration == 0 ||
          (presentation.targetUse &&
           current.presentationTargetGeneration == authority.presentationTargetGeneration));
}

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
    case PlayerInfoVideoValueState::SYSTEM_MANAGED:
      return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(39314);
    case PlayerInfoVideoValueState::UNVERIFIED:
      return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(39292);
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

void AddFelRow(std::vector<PlayerInfoVideoSectionModel>& sections,
               PlayerInfoVideoSection section,
               PlayerInfoVideoField field,
               std::string value)
{
  auto found = std::find_if(sections.begin(), sections.end(),
                            [section](const auto& item) { return item.section == section; });
  if (found == sections.end())
  {
    sections.push_back({section, {}});
    found = std::prev(sections.end());
  }
  found->rows.push_back({field, PlayerInfoVideoValueState::VALUE, std::move(value)});
}

//! The GPU this session renders on, from the renderer's own device inventory, placed after the
//! Renderer row. When another GPU drives the display the frames are copied across (PRIME), and
//! the value names both. No row when the renderer has published no device (OpenGL).
void AppendRenderDeviceRow(PlayerInfoVideoViewModel& view)
{
  using namespace KODI::RENDERING;
  const auto devices = CGraphicsRenderDeviceInventory::Snapshot();
  const auto inUse = std::find_if(devices.begin(), devices.end(),
                                  [](const auto& device) { return device.inUse; });
  if (inUse == devices.end())
    return;

  std::string value = inUse->name;
  if (!inUse->drivesDisplay)
  {
    const auto display = std::find_if(devices.begin(), devices.end(),
                                      [](const auto& device) { return device.drivesDisplay; });
    if (display != devices.end())
      value = StringUtils::Format(
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(40943), inUse->name,
          display->name);
  }

  auto section = std::find_if(view.technical.begin(), view.technical.end(), [](const auto& item) {
    return item.section == PlayerInfoVideoSection::VIDEO_PROCESSING;
  });
  if (section == view.technical.end())
  {
    view.technical.push_back({PlayerInfoVideoSection::VIDEO_PROCESSING, {}});
    section = std::prev(view.technical.end());
  }
  auto& rows = section->rows;
  const auto renderer = std::find_if(rows.begin(), rows.end(), [](const auto& row) {
    return row.field == PlayerInfoVideoField::RENDERER;
  });
  rows.insert(renderer == rows.end() ? rows.begin() : std::next(renderer),
              {PlayerInfoVideoField::RENDER_DEVICE, PlayerInfoVideoValueState::VALUE,
               std::move(value)});
}

void AppendFelCaptureRows(PlayerInfoVideoViewModel& view,
                          const KODI::VIDEO::FelCaptureSnapshot* capture)
{
  if (!capture)
  {
    return;
  }

  // Human-readable FEL capture facts. A capture is a historical exact-frame
  // observation, not a perpetual match to the live scrolling frame number.
  if (capture->rpuStatus == "VALID_EXACT_FRAME")
    AddFelRow(view.technical, PlayerInfoVideoSection::HDR,
              PlayerInfoVideoField::RPU, "Valid · captured frame");

  const bool exactProcessingInput =
      capture->libplaceboInputStatus == "BOUND_TO_EXACT_PRODUCTION_FRAME";
  if (exactProcessingInput)
    AddFelRow(view.technical, PlayerInfoVideoSection::VIDEO_PROCESSING,
              PlayerInfoVideoField::PROCESSING, "libplacebo · captured frame matched");
  if (exactProcessingInput && capture->residualInputActive)
    AddFelRow(view.technical, PlayerInfoVideoSection::VIDEO_PROCESSING,
              PlayerInfoVideoField::PROCESSING, "FEL residual · NLQ active");
  if (capture->productionTargetStatus == "SUBMISSION_ACCEPTED")
    AddFelRow(view.technical, PlayerInfoVideoSection::PRESENTATION,
              PlayerInfoVideoField::RENDER_TARGET, "Render submission · Accepted");
  if (capture->presentationStatus == "CONFIRMED_EXACT_PRESENTED_FEEDBACK")
    AddFelRow(view.technical, PlayerInfoVideoSection::PRESENTATION,
              PlayerInfoVideoField::VIDEO_OUTPUT, "Frame presentation · Confirmed");
}


std::uint64_t FingerprintTechnical(
    const std::vector<PlayerInfoVideoSectionModel>& sections)
{
  std::uint64_t result{1469598103934665603ULL};
  result = AddFingerprint(result, sections.size());
  for (const auto& section : sections)
  {
    result = AddFingerprint(result, static_cast<std::uint64_t>(section.section));
    result = AddFingerprint(result, section.rows.size());
    for (const auto& row : section.rows)
    {
      result = AddFingerprint(result, static_cast<std::uint64_t>(row.field));
      result = AddFingerprint(result, static_cast<std::uint64_t>(row.state));
      result = AddFingerprint(result, VideoRowValue(row));
    }
  }
  return result;
}

std::optional<int> VideoFieldLabel(PlayerInfoVideoField field)
{
  switch (field)
  {
    case PlayerInfoVideoField::FORMAT:
      return 39277;
    case PlayerInfoVideoField::CODEC:
      return 39278;
    case PlayerInfoVideoField::PICTURE:
      return 39279;
    case PlayerInfoVideoField::COLOUR:
      return 737;
    case PlayerInfoVideoField::BIT_DEPTH:
      return 39226;
    case PlayerInfoVideoField::STRUCTURE:
      return 39280;
    case PlayerInfoVideoField::METADATA:
      return 39281;
    case PlayerInfoVideoField::FEL_VERIFICATION:
      return 39282;
    case PlayerInfoVideoField::RPU_PROCESSING:
      return 39295;
    case PlayerInfoVideoField::DECODE:
      return 39218;
    case PlayerInfoVideoField::VIDEO_PIPELINE:
      return 39294;
    case PlayerInfoVideoField::RENDERER:
      return 39219;
    case PlayerInfoVideoField::RENDER_DEVICE:
      return 40936;
    case PlayerInfoVideoField::PROCESSING:
      return 39220;
    case PlayerInfoVideoField::TONE_MAPPING:
      return 39221;
    case PlayerInfoVideoField::TONE_MAPPING_ROUTE:
      return 39315;
    case PlayerInfoVideoField::VIDEO_OUTPUT:
      return 39222;
    case PlayerInfoVideoField::NATIVE_OUTPUT_STORAGE:
      return 39310;
    case PlayerInfoVideoField::SCALING:
      return 39223;
    case PlayerInfoVideoField::CONTAINER:
      return 39245;
    case PlayerInfoVideoField::PROFILE:
      return 39246;
    case PlayerInfoVideoField::LEVEL:
      return 39247;
    case PlayerInfoVideoField::CODED_SIZE:
      return 39248;
    case PlayerInfoVideoField::DISPLAY_SIZE:
      return 39249;
    case PlayerInfoVideoField::FRAME_RATE:
      return 39250;
    case PlayerInfoVideoField::SCAN:
      return 39251;
    case PlayerInfoVideoField::PIXEL_FORMAT:
      return 39252;
    case PlayerInfoVideoField::CHROMA_LOCATION:
      return 39253;
    case PlayerInfoVideoField::PRIMARIES:
      return 39254;
    case PlayerInfoVideoField::TRANSFER:
      return 39255;
    case PlayerInfoVideoField::MATRIX:
      return 39256;
    case PlayerInfoVideoField::RANGE:
      return 39257;
    case PlayerInfoVideoField::HDR_PROFILE:
      return 39258;
    case PlayerInfoVideoField::HDR_LEVEL:
      return 39259;
    case PlayerInfoVideoField::DV_VERSION:
      return 39275;
    case PlayerInfoVideoField::BASE_LAYER:
      return 39260;
    case PlayerInfoVideoField::ENHANCEMENT_LAYER:
      return 39261;
    case PlayerInfoVideoField::RPU:
      return 39262;
    case PlayerInfoVideoField::BL_COMPATIBILITY_ID:
      return 39276;
    case PlayerInfoVideoField::MASTERING_DISPLAY:
      return 39263;
    case PlayerInfoVideoField::WHITE_POINT:
      return 39264;
    case PlayerInfoVideoField::MASTERING_MAXIMUM:
      return 39265;
    case PlayerInfoVideoField::MASTERING_MINIMUM:
      return 39266;
    case PlayerInfoVideoField::MAX_CLL:
      return 39267;
    case PlayerInfoVideoField::MAX_FALL:
      return 39268;
    case PlayerInfoVideoField::DECODED_SIZE:
      return 39269;
    case PlayerInfoVideoField::SURFACE_DEPTH:
      return 39270;
    case PlayerInfoVideoField::IMPORT:
      return 39271;
    case PlayerInfoVideoField::RENDER_TARGET:
      return 39272;
    case PlayerInfoVideoField::TARGET_TRANSFER:
      return 39273;
    default:
      return std::nullopt;
  }
  return std::nullopt;
}

std::optional<int> SectionLabel(PlayerInfoVideoSection section)
{
  switch (section)
  {
    case PlayerInfoVideoSection::SOURCE:
      return 39239;
    case PlayerInfoVideoSection::HDR:
      return 39240;
    case PlayerInfoVideoSection::STATIC_HDR_METADATA:
      return 39241;
    case PlayerInfoVideoSection::DECODE:
      return 39242;
    case PlayerInfoVideoSection::VIDEO_PROCESSING:
      return 39243;
    case PlayerInfoVideoSection::PRESENTATION:
      return 39244;
    case PlayerInfoVideoSection::DISPLAY:
    case PlayerInfoVideoSection::PLAYBACK:
      return std::nullopt;
  }
  return std::nullopt;
}

std::optional<int> AudioFieldLabel(PlayerInfoAudioField field)
{
  switch (field)
  {
    case PlayerInfoAudioField::FORMAT:
      return 39277;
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

void AddTechnicalItem(CFileItemList& items, const std::string& label, const std::string& value,
                      bool sectionHeader)
{
  CFileItemPtr item(new CFileItem("", false));
  item->SetLabel(label);
  item->SetLabel2(value);
  if (sectionHeader)
    item->SetProperty("PlayerInfo.SectionHeader", true);
  items.Add(std::move(item));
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
  m_videoTechnicalItems = std::make_unique<CFileItemList>();
  m_audioSourceItems = std::make_unique<CFileItemList>();
  m_audioOutputItems = std::make_unique<CFileItemList>();
}

CGUIDialogPlayerProcessInfo::~CGUIDialogPlayerProcessInfo(void) = default;

void CGUIDialogPlayerProcessInfo::Open_Internal(bool /*bProcessRenderLoop*/,
                                                const std::string& param)
{
  // The information dialog has no synchronous result. Keep modal input routing,
  // but let the ordinary application owner service playback and GUI deadlines.
  // A nested modal render loop cannot qualify the ordinary owner observation.
  CGUIDialog::Open_Internal(false, param);
  // Preserve the blocking open path's failed-skin cleanup.
  if (IsDialogRunning() && !m_windowLoaded)
    Close(true);
}

void CGUIDialogPlayerProcessInfo::OnInitWindow()
{
  ResetPresentationBindingFingerprints();
  CGUIDialog::OnInitWindow();
  if (m_felCaptureRequestId != 0)
    KODI::VIDEO::FelVideoCapture::GetInstance().Cancel(m_felCaptureRequestId);
  m_felCaptureRequestId = 0;
  m_felCaptureSnapshot.reset();
  m_felCaptureAuthority.reset();
  // Arm only when a current P7 FEL presentation and its authority are available.
  // DoProcess performs that one-shot decision without blocking window opening.
  SetInvalid();
}

void CGUIDialogPlayerProcessInfo::OnDeinitWindow(int nextWindowID)
{
  if (m_felCaptureRequestId != 0)
    KODI::VIDEO::FelVideoCapture::GetInstance().Cancel(m_felCaptureRequestId);
  m_felCaptureRequestId = 0;
  m_felCaptureAuthority.reset();
  m_felCaptureSnapshot.reset();
  CGUIDialog::OnDeinitWindow(nextWindowID);
}

void CGUIDialogPlayerProcessInfo::ResetPresentationBindingFingerprints()
{
  m_nextPresentationRefresh.reset();
  m_lastPresentationFocus.reset();
  m_videoSourceFingerprint.reset();
  m_videoOutputFingerprint.reset();
  m_videoTechnicalFingerprint.reset();
  m_audioSourceFingerprint.reset();
  m_audioOutputFingerprint.reset();
}

bool CGUIDialogPlayerProcessInfo::ShouldRefreshPresentationRows(
    const KODI::VIDEO::VideoPresentationInfo& presentation,
    int focusedControl,
    std::chrono::steady_clock::time_point now,
    bool felCaptureActive,
    bool opportunistic)
{
  // This is the cadence of descriptive rows, not the GUI traversal or player.
  // A frame sequence change alone is not a new presentation authority.
  const auto& previous = m_videoRefresh.snapshot.Presentation();
  const bool authorityChanged =
      previous.IsCurrent() != presentation.IsCurrent() ||
      (presentation.IsCurrent() &&
       (previous.identity.epoch != presentation.identity.epoch ||
        previous.identity.timelineGeneration != presentation.identity.timelineGeneration ||
        previous.rendererCapabilities.rendererExecutionGeneration !=
            presentation.rendererCapabilities.rendererExecutionGeneration ||
        previous.decoderRoute != presentation.decoderRoute ||
        previous.colorPolicy.rendererGeneration != presentation.colorPolicy.rendererGeneration ||
        previous.colorPolicy.displayGeneration != presentation.colorPolicy.displayGeneration ||
        previous.colorPolicy.settingsGeneration != presentation.colorPolicy.settingsGeneration ||
        previous.targetUse != presentation.targetUse));
  if (!felCaptureActive && !authorityChanged && m_lastPresentationFocus == focusedControl &&
      m_nextPresentationRefresh &&
      now < *m_nextPresentationRefresh -
                (opportunistic ? PRESENTATION_REFRESH_OPPORTUNITY : std::chrono::milliseconds(0)))
    return false;

  m_lastPresentationFocus = focusedControl;
  m_nextPresentationRefresh = now + PRESENTATION_REFRESH_INTERVAL;
  return true;
}

void CGUIDialogPlayerProcessInfo::DoProcess(unsigned int currentTime,
                                            CDirtyRegionList& dirtyregions)
{
  const auto appPlayer = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  const auto presentation = appPlayer ? appPlayer->GetVideoPresentationInfo()
                                      : KODI::VIDEO::VideoPresentationInfo{};
  const bool felSource = IsConfirmedFel(presentation);
  auto& capture = KODI::VIDEO::FelVideoCapture::GetInstance();

  // One capture per dialog opening. Non-FEL and incomplete source classifications
  // do not consume the attempt; wait for both FEL and its exact authority.
  if (felSource && m_felCaptureRequestId == 0)
  {
    const auto authority = CaptureAuthority(presentation);
    if (CaptureAuthorityReady(authority))
    {
      m_felCaptureRequestId = capture.Begin(authority);
      m_felCaptureAuthority = authority;
    }
  }

  if (m_felCaptureRequestId != 0 && !m_felCaptureSnapshot)
  {
    // Cancel only this dialog's request when an observed current presentation
    // changes generation. A temporary no-current gap is not a generation change.
    if (presentation.IsCurrent() && m_felCaptureAuthority &&
        !CaptureAuthorityMatches(presentation, *m_felCaptureAuthority))
    {
      capture.Cancel(m_felCaptureRequestId);
      m_felCaptureAuthority.reset();
    }
    m_felCaptureSnapshot = capture.GetSnapshot(m_felCaptureRequestId);
  }

  // Always observe the exact video snapshot and service the FEL request above.
  // Only the ordinary descriptive row construction is rate limited. Focus,
  // lifecycle changes and FEL evidence bypass the limit; base GUI processing
  // still runs on every pass, including animation and closing invalidation.
  const int focusedControl = GetFocusedControlID();
  const bool felCaptureActive = felSource || m_felCaptureRequestId != 0;
  const bool opportunistic = appPlayer && presentation.IsCurrent() && !felCaptureActive &&
      KODI::GUILIB::GUIProcessingObservationScope::IsInformationCandidate() &&
      appPlayer->UsesNativeOwnerMediaExecution() && appPlayer->IsPlayingVideo() &&
      appPlayer->IsRenderingVideoLayer() && !appPlayer->IsPausedPlayback() &&
      appPlayer->GetPlaySpeed() == 1.0f && !appPlayer->IsCaching() && !appPlayer->IsInMenu();
  const bool refreshRows = ShouldRefreshPresentationRows(
      presentation, focusedControl, std::chrono::steady_clock::now(), felCaptureActive,
      opportunistic);
  if (felCaptureActive)
    KODI::GUILIB::GUIProcessingObservationScope::ObserveCadence();
  else if (m_nextPresentationRefresh)
  {
    if (opportunistic)
      KODI::GUILIB::GUIProcessingObservationScope::ObserveOpportunisticRefresh(
          *m_nextPresentationRefresh - PRESENTATION_REFRESH_OPPORTUNITY,
          *m_nextPresentationRefresh);
    else
      KODI::GUILIB::GUIProcessingObservationScope::ObserveDeadline(*m_nextPresentationRefresh);
  }
  if (!refreshRows)
  {
    CGUIDialog::DoProcess(currentTime, dirtyregions);
    return;
  }

  RefreshVideoState(presentation);
  AppendRenderDeviceRow(m_videoRefresh.viewModel);
  if (felSource)
  {
    const bool sameAuthority = m_felCaptureAuthority &&
                               CaptureAuthorityMatches(presentation, *m_felCaptureAuthority);
    const auto* evidence = sameAuthority ? m_felCaptureSnapshot.get() : nullptr;

    if (sameAuthority && m_felCaptureRequestId != 0)
      AppendFelCaptureRows(m_videoRefresh.viewModel, evidence);
  }

  std::optional<KODI::AUDIO::AudioPresentationInfo> audioPresentation;
  if (auto* activeAE = CServiceBroker::GetActiveAE())
  {
    KODI::AUDIO::AudioPresentationInfo info;
    if (activeAE->GetAudioPresentationInfo(info))
      audioPresentation = std::move(info);
  }
  RefreshAudioState(std::move(audioPresentation));

  m_gpuTelemetryRows.clear();
  m_gpuTelemetryAuthorityGeneration = 0;
  if (focusedControl == CONTROL_VIDEO_TECHNICAL)
  {
    using namespace KODI::UTILS;
    GpuTelemetrySamplingService::GetInstance().TouchDemand(GpuTelemetryDemandSource::MORE);
    const auto authority = GpuTelemetryStore::GetInstance().GetDeviceAuthority();
    auto snapshot = GpuTelemetryStore::GetInstance().GetSnapshot();
    if (authority && snapshot &&
        snapshot->IsCurrentFor(authority->executionContext, authority->publicationGeneration) &&
        !snapshot->IsStale(GpuTelemetrySnapshot::Clock::now(), std::chrono::seconds(3)))
    {
      m_gpuTelemetryAuthorityGeneration = authority->publicationGeneration;
      if (snapshot->deviceName.IsAvailable())
        m_gpuTelemetryRows.emplace_back(39296, *snapshot->deviceName.value);
      if (snapshot->kodiGraphicsUtilisationPercent.IsAvailable())
        m_gpuTelemetryRows.emplace_back(
            39297, FormatGpuPercent(*snapshot->kodiGraphicsUtilisationPercent.value));
      if (snapshot->kodiVideoEngineUtilisationPercent.IsAvailable())
        m_gpuTelemetryRows.emplace_back(
            39298, FormatGpuPercent(*snapshot->kodiVideoEngineUtilisationPercent.value));
      if (snapshot->graphicsClockHertz.IsAvailable())
        m_gpuTelemetryRows.emplace_back(39299,
                                        FormatGpuClockMHz(*snapshot->graphicsClockHertz.value));
      if (snapshot->memoryClockHertz.IsAvailable())
        m_gpuTelemetryRows.emplace_back(39300,
                                        FormatGpuClockMHz(*snapshot->memoryClockHertz.value));
      if (snapshot->vramUsedBytes.IsAvailable() && snapshot->vramTotalBytes.IsAvailable())
        m_gpuTelemetryRows.emplace_back(
            39301,
            FormatGpuMemoryMiB(*snapshot->vramUsedBytes.value) + " / " +
                FormatGpuMemoryMiB(*snapshot->vramTotalBytes.value));
    }
  }

  // Opening already invalidates the dialog. Subsequent passes
  // only require explicit invalidation when a binding changes.
  if (BindPresentationRows())
    SetInvalid();

  CGUIDialog::DoProcess(currentTime, dirtyregions);
}

bool CGUIDialogPlayerProcessInfo::BindPresentationRows()
{
  // Evaluate every binding before combining the results.
  const bool videoSourceChanged = BindVideoSource();
  const bool videoOutputChanged = BindVideoOutput();
  const bool videoTechnicalChanged = BindVideoTechnical();
  const bool audioSourceChanged = BindAudioSource();
  const bool audioOutputChanged = BindAudioOutput();

  return videoSourceChanged || videoOutputChanged ||
         videoTechnicalChanged || audioSourceChanged ||
         audioOutputChanged;
}

bool CGUIDialogPlayerProcessInfo::BindVideoSource()
{
  const auto fingerprint = FingerprintRows(m_videoRefresh.viewModel.normalSource);
  if (m_videoSourceFingerprint && *m_videoSourceFingerprint == fingerprint)
    return false;
  BindRows(*this, CONTROL_VIDEO_SOURCE, *m_videoSourceItems, m_videoRefresh.viewModel.normalSource);
  m_videoSourceFingerprint = fingerprint;
  return true;
}

bool CGUIDialogPlayerProcessInfo::BindVideoOutput()
{
  const auto fingerprint = FingerprintRows(m_videoRefresh.viewModel.normalOutput);
  if (m_videoOutputFingerprint && *m_videoOutputFingerprint == fingerprint)
    return false;
  BindRows(*this, CONTROL_VIDEO_OUTPUT, *m_videoOutputItems, m_videoRefresh.viewModel.normalOutput);
  m_videoOutputFingerprint = fingerprint;
  return true;
}

bool CGUIDialogPlayerProcessInfo::BindVideoTechnical()
{
  auto fingerprint = FingerprintTechnical(m_videoRefresh.viewModel.technical);
  fingerprint = AddFingerprint(fingerprint, m_gpuTelemetryAuthorityGeneration);
  for (const auto& [label, value] : m_gpuTelemetryRows)
  {
    fingerprint = AddFingerprint(fingerprint, static_cast<std::uint64_t>(label));
    fingerprint = AddFingerprint(fingerprint, value);
  }
  if (m_videoTechnicalFingerprint && *m_videoTechnicalFingerprint == fingerprint)
    return false;

  CGUIMessage reset(GUI_MSG_LABEL_RESET, GetID(), CONTROL_VIDEO_TECHNICAL);
  OnMessage(reset);
  m_videoTechnicalItems->Clear();
  const auto& localize = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  for (const auto& section : m_videoRefresh.viewModel.technical)
  {
    const auto sectionLabel = SectionLabel(section.section);
    if (!sectionLabel || section.rows.empty())
      continue;
    // This is an output-execution section, distinct from source HDR metadata.
    // The installed localisation catalogue may predate the source tree.
    std::string sectionHeading = localize.Get(*sectionLabel);
    if (section.section == PlayerInfoVideoSection::VIDEO_PROCESSING &&
        (sectionHeading.empty() || sectionHeading == "39243" ||
         sectionHeading == "Video processing"))
      sectionHeading = "Output video processing";
    AddTechnicalItem(*m_videoTechnicalItems, sectionHeading, {}, true);
    for (const auto& row : section.rows)
    {
      const auto fieldLabel = VideoFieldLabel(row.field);
      if (!fieldLabel)
        continue;
      // Source catalogues may be newer than the installed language resources.
      // Do not render an anonymous value when the E3 RPU label is unavailable.
      std::string label = localize.Get(*fieldLabel);
      if (row.field == PlayerInfoVideoField::RPU_PROCESSING &&
          (label.empty() || label == "39295"))
        label = "RPU processing";
      AddTechnicalItem(*m_videoTechnicalItems, label, VideoRowValue(row), false);
    }
  }
  for (const auto& [labelId, value] : m_gpuTelemetryRows)
    AddTechnicalItem(*m_videoTechnicalItems, localize.Get(labelId), value, false);
  CGUIMessage bind(GUI_MSG_LABEL_BIND, GetID(), CONTROL_VIDEO_TECHNICAL, 0, 0,
                   m_videoTechnicalItems.get());
  OnMessage(bind);
  m_videoTechnicalFingerprint = fingerprint;
  return true;
}

bool CGUIDialogPlayerProcessInfo::BindAudioSource()
{
  const auto fingerprint = FingerprintRows(m_audioRefresh.viewModel.normalSource);
  const bool fingerprintChanged =
      !m_audioSourceFingerprint || *m_audioSourceFingerprint != fingerprint;

  if (!fingerprintChanged)
    return false;

  BindRows(*this, CONTROL_AUDIO_SOURCE, *m_audioSourceItems, m_audioRefresh.viewModel.normalSource);
  m_audioSourceFingerprint = fingerprint;
  return true;
}

bool CGUIDialogPlayerProcessInfo::BindAudioOutput()
{
  const auto fingerprint = FingerprintRows(m_audioRefresh.viewModel.normalOutput);
  const bool fingerprintChanged =
      !m_audioOutputFingerprint || *m_audioOutputFingerprint != fingerprint;

  if (!fingerprintChanged)
    return false;

  BindRows(*this, CONTROL_AUDIO_OUTPUT, *m_audioOutputItems, m_audioRefresh.viewModel.normalOutput);
  m_audioOutputFingerprint = fingerprint;
  return true;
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
  const bool moreActive = GetProperty("PlayerInfoDialogFocus").asInteger() == 5566;

  if (action.GetID() == ACTION_NAV_BACK && moreActive)
  {
    SetProperty("PlayerInfoDialogFocus", 5552);
    SetFocus(5552);
    return true;
  }

  if (action.GetID() == ACTION_PREVIOUS_MENU)
  {
    SetProperty("PlayerInfoDialogFocus", 5552);
    if (auto* videoOsd =
            CServiceBroker::GetGUI()->GetWindowManager().GetDialog(WINDOW_DIALOG_VIDEO_OSD);
        videoOsd && videoOsd->IsDialogRunning())
    {
      videoOsd->Close(true);
    }
    Close();
    return true;
  }

  if (action.GetID() == ACTION_PLAYER_PROCESS_INFO)
  {
    Close();
    return true;
  }
  return CGUIDialog::OnAction(action);
}
