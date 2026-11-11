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
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"

#include <cstdint>
#include <algorithm>
#include <iterator>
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
constexpr int CONTROL_VIDEO_TECHNICAL{5565};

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

std::string CaptureContributorValue(const KODI::VIDEO::FelCaptureContributor& contributor,
                                    const std::string& status)
{
  std::string value = status;
  value += " • source=" + std::to_string(contributor.identity.packetSequence) + ":" +
           std::to_string(contributor.identity.timelineGeneration) +
           " decoderEpoch=" + std::to_string(contributor.decoderEpoch);
  value += " • " + contributor.pixelFormat + " " + std::to_string(contributor.width) + "x" +
           std::to_string(contributor.height) + " " + std::to_string(contributor.sampleDepth) +
           "-bit planes=" + std::to_string(contributor.planeCount) + " • codec/backend=" +
           (contributor.codec.empty() ? "UNVERIFIED" : contributor.codec);
  value += " • " + contributor.measurementStatus;
  if (!contributor.pixelSha256.empty())
    value += " • SHA-256 " + contributor.pixelSha256;
  return value;
}

void AppendFelCaptureRows(PlayerInfoVideoViewModel& view,
                          const KODI::VIDEO::FelCaptureSnapshot* capture)
{
  using KODI::VIDEO::FelCaptureOutcome;
  if (!capture)
  {
    AddFelRow(view.technical, PlayerInfoVideoSection::HDR, PlayerInfoVideoField::HDR_PROFILE,
              "One-shot capture armed; waiting for an exact Profile 7 FEL frame");
    return;
  }

  const std::string source = capture->sourceStatus == "UNVERIFIED"
                                 ? "UNVERIFIED • " + capture->terminalReason
                                 : capture->sourceStatus;
  AddFelRow(view.technical, PlayerInfoVideoSection::HDR, PlayerInfoVideoField::HDR_PROFILE,
            source + (capture->picture.IsPresentationAdmissible()
                          ? " • frame=" + std::to_string(capture->picture.epoch) + ":" +
                                std::to_string(capture->picture.sequence) + ":" +
                                std::to_string(capture->picture.timelineGeneration)
                          : std::string{}));
  AddFelRow(view.technical, PlayerInfoVideoSection::HDR, PlayerInfoVideoField::BASE_LAYER,
            CaptureContributorValue(capture->baseLayer, capture->baseLayerStatus) +
                (capture->packet.packedAccessUnitObserved || capture->packet.blRpuAccessUnitObserved
                     ? " • packed/BL-RPU packet=" +
                           std::to_string(capture->packet.packedStreamId) + "/" +
                           std::to_string(capture->packet.blRpuStreamId) + " sizes=" +
                           std::to_string(capture->packet.packedAccessUnitSize) + "/" +
                           std::to_string(capture->packet.blRpuAccessUnitSize) + " decoder-epochs=" +
                           std::to_string(capture->packet.packedDecoderEpoch) + "/" +
                           std::to_string(capture->packet.blRpuDecoderEpoch)
                     : " • compressed packet facts unavailable"));
  AddFelRow(view.technical, PlayerInfoVideoSection::HDR, PlayerInfoVideoField::ENHANCEMENT_LAYER,
            CaptureContributorValue(capture->enhancementLayer,
                                    capture->enhancementLayerStatus) +
                (capture->packet.enhancementAccessUnitObserved
                     ? " • EL packet=" +
                           std::to_string(capture->packet.enhancementStreamId) + " size=" +
                           std::to_string(capture->packet.enhancementAccessUnitSize) +
                           " decoder-epoch=" +
                           std::to_string(capture->packet.enhancementDecoderEpoch)
                     : " • EL compressed packet fact unavailable"));
  AddFelRow(view.technical, PlayerInfoVideoSection::HDR, PlayerInfoVideoField::RPU,
            capture->rpuStatus + " • bytes=" + std::to_string(capture->rpuPayloadSize) +
                (capture->rpuSha256.empty()
                     ? std::string{}
                     : " • SHA-256 " + capture->rpuSha256));
  AddFelRow(view.technical, PlayerInfoVideoSection::VIDEO_PROCESSING,
            PlayerInfoVideoField::PROCESSING,
            "libplacebo: " + capture->libplaceboInputStatus);
  AddFelRow(view.technical, PlayerInfoVideoSection::VIDEO_PROCESSING,
            PlayerInfoVideoField::PROCESSING,
            std::string("Residual: ") +
                (capture->residualInputActive ? "NLQ active in exact libplacebo input; "
                                              : "NLQ input UNVERIFIED; ") +
                capture->residualExecutionStatus);
  AddFelRow(view.technical, PlayerInfoVideoSection::VIDEO_PROCESSING,
            PlayerInfoVideoField::PROCESSING,
            "Reconstructed pixels: " + capture->reconstructedPixelStatus);
  AddFelRow(view.technical, PlayerInfoVideoSection::PRESENTATION,
            PlayerInfoVideoField::RENDER_TARGET,
            "Production target: " + capture->productionTargetStatus +
                (capture->renderContextGeneration == 0
                     ? std::string{}
                     : " • context=" + std::to_string(capture->renderBackend) + "/" +
                           std::to_string(capture->renderPhysicalDevice) + "/" +
                           std::to_string(capture->renderContextGeneration)) +
                (capture->targetGeneration == 0
                     ? std::string{}
                     : " • target-generation " + std::to_string(capture->targetGeneration)) +
                (capture->targetContentGeneration == 0
                     ? std::string{}
                     : " • content-generation " +
                           std::to_string(capture->targetContentGeneration)) +
                (capture->workGeneration == 0
                     ? std::string{}
                     : " • work-generation " + std::to_string(capture->workGeneration)));
  AddFelRow(view.technical, PlayerInfoVideoSection::PRESENTATION,
            PlayerInfoVideoField::VIDEO_OUTPUT,
            "Composition: " + capture->compositionStatus);
  AddFelRow(view.technical, PlayerInfoVideoSection::PRESENTATION,
            PlayerInfoVideoField::VIDEO_OUTPUT,
            "Presentation: " + capture->presentationStatus +
                (capture->feedbackId == 0
                     ? std::string{}
                     : " • feedback " + std::to_string(capture->feedbackId)) +
                (capture->presentationTargetGeneration == 0
                     ? std::string{}
                     : " • presentation-target-generation " +
                           std::to_string(capture->presentationTargetGeneration)) +
                (capture->nativeAttempt.IsValid()
                     ? " • surface/swapchain/image/serial=" +
                           std::to_string(capture->nativeAttempt.surfaceGeneration) + "/" +
                           std::to_string(capture->nativeAttempt.swapchainGeneration) + "/" +
                           std::to_string(capture->nativeAttempt.imageGeneration) + "/" +
                           std::to_string(capture->nativeAttempt.serial)
                     : std::string{}) +
                (capture->outputIdentity.IsValid()
                     ? " • runtime=" + std::to_string(capture->outputIdentity.runtimeOwnerIdentity) +
                           "/" + std::to_string(capture->outputIdentity.runtimeGeneration) +
                           " • output-target=" +
                           std::to_string(capture->outputIdentity.targetGeneration) +
                           " • image=" + std::to_string(capture->outputIdentity.imageGeneration) +
                           " • ticket=" +
                           std::to_string(capture->outputIdentity.workTicketIdentity.value)
                     : std::string{}));
  if (capture->outcome == FelCaptureOutcome::INVALIDATED)
  {
    AddFelRow(view.technical, PlayerInfoVideoSection::PRESENTATION,
              PlayerInfoVideoField::VIDEO_OUTPUT,
              "Capture invalidated: " + capture->terminalReason);
  }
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

void CGUIDialogPlayerProcessInfo::OnInitWindow()
{
  ResetPresentationBindingFingerprints();
  CGUIDialog::OnInitWindow();
  if (m_felCaptureRequestId != 0)
    KODI::VIDEO::FelVideoCapture::GetInstance().Cancel(m_felCaptureRequestId);
  m_felCaptureSnapshot.reset();
  m_felCaptureAuthority.reset();
  const auto appPlayer = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  const auto presentation = appPlayer ? appPlayer->GetVideoPresentationInfo()
                                      : KODI::VIDEO::VideoPresentationInfo{};
  KODI::VIDEO::FelCaptureAuthority authority;
  if (presentation.IsCurrent())
  {
    authority.sourceLifetime = VideoSourceLifetimeIdentity::FromPicture(presentation.identity);
    authority.rendererExecutionGeneration =
        presentation.rendererCapabilities.rendererExecutionGeneration;
    authority.rendererPolicyGeneration = presentation.colorPolicy.rendererGeneration;
    authority.displayGeneration = presentation.colorPolicy.displayGeneration;
    authority.settingsGeneration = presentation.colorPolicy.settingsGeneration;
    if (presentation.targetUse)
      authority.presentationTargetGeneration = presentation.targetUse->targetGeneration.value;
  }
  m_felCaptureAuthority = authority;
  m_felCaptureRequestId = KODI::VIDEO::FelVideoCapture::GetInstance().Begin(authority);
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
  m_videoSourceFingerprint.reset();
  m_videoOutputFingerprint.reset();
  m_videoTechnicalFingerprint.reset();
  m_audioSourceFingerprint.reset();
  m_audioOutputFingerprint.reset();
}

void CGUIDialogPlayerProcessInfo::DoProcess(unsigned int currentTime,
                                            CDirtyRegionList& dirtyregions)
{
  const auto appPlayer = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  const auto presentation = appPlayer ? appPlayer->GetVideoPresentationInfo()
                                      : KODI::VIDEO::VideoPresentationInfo{};
  if (m_felCaptureRequestId != 0 && !m_felCaptureSnapshot)
  {
    if (presentation.IsCurrent() &&
        (!m_felCaptureAuthority ||
         VideoSourceLifetimeIdentity::FromPicture(presentation.identity) !=
             m_felCaptureAuthority->sourceLifetime ||
         presentation.rendererCapabilities.rendererExecutionGeneration !=
             m_felCaptureAuthority->rendererExecutionGeneration ||
         presentation.colorPolicy.rendererGeneration !=
             m_felCaptureAuthority->rendererPolicyGeneration ||
         presentation.colorPolicy.displayGeneration != m_felCaptureAuthority->displayGeneration ||
         presentation.colorPolicy.settingsGeneration != m_felCaptureAuthority->settingsGeneration ||
         (m_felCaptureAuthority->presentationTargetGeneration != 0 &&
          (!presentation.targetUse ||
           presentation.targetUse->targetGeneration.value !=
               m_felCaptureAuthority->presentationTargetGeneration))))
    {
      KODI::VIDEO::FelVideoCapture::GetInstance().Invalidate(
          0, 0, "PLAYBACK_OR_RENDERER_GENERATION_CHANGED_BEFORE_CAPTURE_COMPLETED");
    }
    m_felCaptureSnapshot =
        KODI::VIDEO::FelVideoCapture::GetInstance().GetSnapshot(m_felCaptureRequestId);
  }
  RefreshVideoState(presentation);
  AppendFelCaptureRows(m_videoRefresh.viewModel,
                       m_felCaptureSnapshot.get());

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
  BindVideoTechnical();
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

void CGUIDialogPlayerProcessInfo::BindVideoTechnical()
{
  const auto fingerprint = FingerprintTechnical(m_videoRefresh.viewModel.technical);
  if (m_videoTechnicalFingerprint && *m_videoTechnicalFingerprint == fingerprint)
    return;

  CGUIMessage reset(GUI_MSG_LABEL_RESET, GetID(), CONTROL_VIDEO_TECHNICAL);
  OnMessage(reset);
  m_videoTechnicalItems->Clear();
  const auto& localize = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  for (const auto& section : m_videoRefresh.viewModel.technical)
  {
    const auto sectionLabel = SectionLabel(section.section);
    if (!sectionLabel || section.rows.empty())
      continue;
    AddTechnicalItem(*m_videoTechnicalItems, localize.Get(*sectionLabel), {}, true);
    for (const auto& row : section.rows)
    {
      const auto fieldLabel = VideoFieldLabel(row.field);
      if (!fieldLabel)
        continue;
      AddTechnicalItem(*m_videoTechnicalItems, localize.Get(*fieldLabel), VideoRowValue(row), false);
    }
  }
  CGUIMessage bind(GUI_MSG_LABEL_BIND, GetID(), CONTROL_VIDEO_TECHNICAL, 0, 0,
                   m_videoTechnicalItems.get());
  OnMessage(bind);
  m_videoTechnicalFingerprint = fingerprint;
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
