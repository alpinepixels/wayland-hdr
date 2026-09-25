/*
 *  Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "LibplaceboGpuStageFences.h"
#include "utils/VulkanDiagnosticControl.h"

#include "utils/log.h"

#include <EGL/egl.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
OpenGLGpuStageFenceApi DefaultApi()
{
  using GraphicsResetStatus = GLenum (*)();
  auto resetStatus = reinterpret_cast<GraphicsResetStatus>(
      eglGetProcAddress("glGetGraphicsResetStatus"));
  if (resetStatus == nullptr)
    resetStatus = reinterpret_cast<GraphicsResetStatus>(
        eglGetProcAddress("glGetGraphicsResetStatusARB"));
  return {glFenceSync, glClientWaitSync, glDeleteSync, resetStatus, pl_opengl_unwrap};
}

bool IsTerminal(GpuStageFenceState state)
{
  return state == GpuStageFenceState::NONE || state == GpuStageFenceState::SIGNALED ||
         state == GpuStageFenceState::WAIT_FAILED;
}

const char* GraphicsResetStatusName(GLenum status)
{
  switch (status)
  {
    case GL_NO_ERROR:
      return "NO_ERROR";
#ifdef GL_GUILTY_CONTEXT_RESET
    case GL_GUILTY_CONTEXT_RESET:
      return "GUILTY_CONTEXT_RESET";
#endif
#ifdef GL_INNOCENT_CONTEXT_RESET
    case GL_INNOCENT_CONTEXT_RESET:
      return "INNOCENT_CONTEXT_RESET";
#endif
#ifdef GL_UNKNOWN_CONTEXT_RESET
    case GL_UNKNOWN_CONTEXT_RESET:
      return "UNKNOWN_CONTEXT_RESET";
#endif
    default:
      return "UNRECOGNIZED";
  }
}

std::string TextureIds(const std::vector<unsigned int>& textures)
{
  std::string result{"["};
  for (std::size_t index = 0; index < textures.size(); ++index)
  {
    if (index != 0)
      result += ',';
    result += std::to_string(textures[index]);
  }
  result += ']';
  return result;
}

} // unnamed namespace

struct CLibplaceboGpuStageFenceTrace::Fence
{
  GLsync sync{};
  GpuStageFenceState state{GpuStageFenceState::NONE};
};

struct CLibplaceboGpuStageFenceTrace::Record
{
  Record(RendererWorkIdentity workIn, VideoPictureIdentity presentationIn)
    : work(std::move(workIn)), presentation(std::move(presentationIn))
  {
  }

  RendererWorkIdentity work;
  VideoPictureIdentity presentation;
  std::vector<unsigned int> sourceTextures;
  unsigned int targetTexture{};
  unsigned int targetFramebuffer{};
  unsigned int presenterTexture{};
  unsigned int presenterFramebuffer{};
  std::vector<LibplaceboSoftwareUploadPlaneDiagnostic> uploadPlanes;
  std::vector<unsigned int> uploadTextures;
  Fence upload;
  Fence render;
  Fence presenter;
};

CLibplaceboGpuStageFenceTrace::~CLibplaceboGpuStageFenceTrace() = default;

const char* GpuStageFenceStateName(GpuStageFenceState state)
{
  switch (state)
  {
    case GpuStageFenceState::NONE:
      return "NONE";
    case GpuStageFenceState::ISSUED:
      return "ISSUED";
    case GpuStageFenceState::PENDING:
      return "PENDING";
    case GpuStageFenceState::SIGNALED:
      return "SIGNALED";
    case GpuStageFenceState::WAIT_FAILED:
      return "WAIT_FAILED";
  }
  return "UNKNOWN";
}

CLibplaceboGpuStageFenceTrace::CLibplaceboGpuStageFenceTrace(OpenGLGpuStageFenceApi api,
                                                               std::size_t capacity)
  : m_api(api.fenceSync != nullptr ? api : DefaultApi()), m_capacity(std::max<std::size_t>(1, capacity))
{
}

bool CLibplaceboGpuStageFenceTrace::IsEnabled()
{
  const char* value = std::getenv("KODI_STAGE5_DIAGNOSTIC_GPU_STAGE_FENCES");
  return value != nullptr && std::strcmp(value, "1") == 0;
}

CLibplaceboGpuStageFenceTrace::Record* CLibplaceboGpuStageFenceTrace::Find(
    const RendererWorkIdentity& work)
{
  const auto item = std::find_if(m_records.begin(), m_records.end(),
                                 [&work](const auto& record) { return record.work == work; });
  return item == m_records.end() ? nullptr : &*item;
}

CLibplaceboGpuStageFenceTrace::Record& CLibplaceboGpuStageFenceTrace::GetOrCreate(
    const RendererWorkIdentity& work, const VideoPictureIdentity& presentation)
{
  if (auto* existing = Find(work))
    return *existing;
  EvictIfRequired();
  m_records.emplace_back(work, presentation);
  return m_records.back();
}

void CLibplaceboGpuStageFenceTrace::Destroy(Fence& fence)
{
  if (fence.sync != nullptr && m_api.deleteSync != nullptr)
    m_api.deleteSync(fence.sync);
  fence.sync = nullptr;
}

bool CLibplaceboGpuStageFenceTrace::AllTerminal(const Record& record)
{
  return IsTerminal(record.upload.state) && IsTerminal(record.render.state) &&
         IsTerminal(record.presenter.state);
}

void CLibplaceboGpuStageFenceTrace::EvictIfRequired()
{
  if (m_records.size() < m_capacity)
    return;

  auto item = std::find_if(m_records.begin(), m_records.end(),
                           [](const auto& record) { return AllTerminal(record); });
  if (item == m_records.end())
    item = m_records.begin();

  Destroy(item->upload);
  Destroy(item->render);
  Destroy(item->presenter);
  m_records.erase(item);
}

unsigned int CLibplaceboGpuStageFenceTrace::UnwrapTexture(pl_gpu gpu,
                                                          pl_tex texture,
                                                          unsigned int* framebuffer) const
{
  if (gpu == nullptr || texture == nullptr || m_api.unwrap == nullptr)
    return 0;
  unsigned int target{};
  int format{};
  unsigned int unwrappedFramebuffer{};
  const unsigned int nativeTexture =
      m_api.unwrap(gpu, texture, &target, &format, &unwrappedFramebuffer);
  if (framebuffer != nullptr)
    *framebuffer = unwrappedFramebuffer;
  return nativeTexture;
}

void CLibplaceboGpuStageFenceTrace::Issue(Record& record,
                                          Fence& fence,
                                          std::string_view stage)
{
  if (fence.state != GpuStageFenceState::NONE || m_api.fenceSync == nullptr)
    return;
  fence.sync = m_api.fenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
  if (fence.sync == nullptr)
  {
    fence.state = GpuStageFenceState::WAIT_FAILED;
  }
  else
  {
    fence.state = GpuStageFenceState::ISSUED;
  }
  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGDEBUG,
             "STAGE5-GPU-STAGE {}-fence work={} handle=slot {}:{} identity={}:{}:{} "
             "fence={} state={} sourceTex={} targetTex={} targetFbo={} presenterTex={} framebuffer={}",
             stage, record.work.workGeneration, record.work.slot.index, record.work.slot.generation,
             record.presentation.epoch, record.presentation.sequence,
             record.presentation.timelineGeneration,
             reinterpret_cast<uintptr_t>(fence.sync), GpuStageFenceStateName(fence.state),
             TextureIds(record.sourceTextures), record.targetTexture, record.targetFramebuffer,
             record.presenterTexture, record.presenterFramebuffer);
}

void CLibplaceboGpuStageFenceTrace::LogUploadParameters(const Record& record) const
{
  for (std::size_t index = 0; index < record.uploadPlanes.size(); ++index)
  {
    const auto& plane = record.uploadPlanes[index];
    const unsigned int texture = index < record.uploadTextures.size() ? record.uploadTextures[index] : 0;
    KODI_VULKAN_DIAGNOSTIC_LOGF(
        LOGDEBUG,
        "STAGE5-GPU-STAGE upload-params work={} handle=slot {}:{} identity={}:{}:{} plane={} "
        "sourcePtr=0x{:x} originalStride={} normalizedPtr=0x{:x} normalizedStride={} "
        "width={} height={} minimumRowBytes={} actualRowBytes={} componentSize={} plFmt={} texture={}",
        record.work.workGeneration, record.work.slot.index, record.work.slot.generation,
        record.presentation.epoch, record.presentation.sequence,
        record.presentation.timelineGeneration, index, plane.sourcePointer, plane.originalRowStride,
        plane.normalizedPointer, plane.normalizedRowStride, plane.width, plane.height,
        plane.minimumRowBytes, plane.normalizedRowStride, plane.componentSize, plane.formatName,
        texture);
  }
}

void CLibplaceboGpuStageFenceTrace::IssueUploadFence(
    const LibplaceboBackendSnapshot& backend,
    const RendererWorkIdentity& work,
    const VideoPictureIdentity& presentation,
    const std::vector<const LibplaceboImportedResourceBundle*>& sources)
{
  if (!backend.IsReady())
    return;
  bool hasSoftwareUpload{};
  Record& record = GetOrCreate(work, presentation);
  for (const auto* source : sources)
  {
    if (source == nullptr)
      continue;
    for (const auto& plane : source->planes)
      record.sourceTextures.emplace_back(UnwrapTexture(backend.gpu, plane.texture));
    if (source->importer == LibplaceboFrameImporterKind::SOFTWARE &&
        source->softwareUploadDiagnostics)
    {
      hasSoftwareUpload = true;
      record.uploadPlanes.insert(record.uploadPlanes.end(), source->softwareUploadDiagnostics->planes.begin(),
                                 source->softwareUploadDiagnostics->planes.end());
      for (const auto& plane : source->planes)
        record.uploadTextures.emplace_back(UnwrapTexture(backend.gpu, plane.texture));
    }
  }
  if (!hasSoftwareUpload)
    return;
  LogUploadParameters(record);
  Issue(record, record.upload, "upload");
}

void CLibplaceboGpuStageFenceTrace::IssueRenderFence(
    const LibplaceboBackendSnapshot& backend,
    const RendererWorkIdentity& work,
    const VideoPictureIdentity& presentation,
    const std::vector<const LibplaceboImportedResourceBundle*>& sources,
    pl_tex target)
{
  if (!backend.IsReady())
    return;
  Record& record = GetOrCreate(work, presentation);
  if (record.sourceTextures.empty())
  {
    for (const auto* source : sources)
      if (source != nullptr)
        for (const auto& plane : source->planes)
          record.sourceTextures.emplace_back(UnwrapTexture(backend.gpu, plane.texture));
  }
  record.targetTexture = UnwrapTexture(backend.gpu, target, &record.targetFramebuffer);
  Issue(record, record.render, "render");
}

void CLibplaceboGpuStageFenceTrace::IssuePresenterFence(
    const LibplaceboBackendSnapshot& backend,
    const RendererWorkIdentity& work,
    const VideoPictureIdentity& presentation,
    unsigned int sampledTexture,
    unsigned int framebuffer)
{
  if (!backend.IsReady())
    return;
  Record& record = GetOrCreate(work, presentation);
  record.presenterTexture = sampledTexture;
  record.presenterFramebuffer = framebuffer;
  Issue(record, record.presenter, "presenter");
}

void CLibplaceboGpuStageFenceTrace::PollFence(Record& record,
                                              Fence& fence,
                                              std::string_view stage)
{
  if ((fence.state != GpuStageFenceState::ISSUED && fence.state != GpuStageFenceState::PENDING) ||
      fence.sync == nullptr || m_api.clientWaitSync == nullptr)
  {
    return;
  }
  const GLenum outcome = m_api.clientWaitSync(fence.sync, 0, 0);
  const GpuStageFenceState next =
      outcome == GL_ALREADY_SIGNALED || outcome == GL_CONDITION_SATISFIED
          ? GpuStageFenceState::SIGNALED
          : outcome == GL_TIMEOUT_EXPIRED ? GpuStageFenceState::PENDING
                                          : GpuStageFenceState::WAIT_FAILED;
  if (next == fence.state)
    return;
  fence.state = next;
  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGDEBUG,
             "STAGE5-GPU-STAGE fence-state work={} handle=slot {}:{} identity={}:{}:{} "
             "stage={} state={}",
             record.work.workGeneration, record.work.slot.index, record.work.slot.generation,
             record.presentation.epoch, record.presentation.sequence,
             record.presentation.timelineGeneration, stage, GpuStageFenceStateName(next));
  if (next == GpuStageFenceState::WAIT_FAILED)
    Snapshot("WAIT_FAILED");
}

void CLibplaceboGpuStageFenceTrace::ObserveResetStatus() const
{
  if (m_api.graphicsResetStatus == nullptr)
    return;
  const GLenum status = m_api.graphicsResetStatus();
  if (status == m_lastResetStatus)
    return;
  m_lastResetStatus = status;
  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGDEBUG, "STAGE5-GPU-STAGE reset-status status={} code=0x{:x}",
             GraphicsResetStatusName(status), static_cast<unsigned int>(status));
  if (status != GL_NO_ERROR)
    Snapshot("GRAPHICS_RESET");
}

void CLibplaceboGpuStageFenceTrace::Poll(const LibplaceboBackendSnapshot& backend)
{
  if (!backend.IsReady())
    return;
  ObserveResetStatus();
  for (auto& record : m_records)
  {
    PollFence(record, record.upload, "UPLOAD");
    PollFence(record, record.render, "RENDER");
    PollFence(record, record.presenter, "PRESENTER");
  }
}

void CLibplaceboGpuStageFenceTrace::Snapshot(std::string_view trigger) const
{
  constexpr std::size_t MAX_SNAPSHOT_RECORDS = 32;
  const std::size_t first = m_records.size() > MAX_SNAPSHOT_RECORDS
                                ? m_records.size() - MAX_SNAPSHOT_RECORDS
                                : 0;
  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGWARNING, "STAGE5-GPU-STAGE snapshot trigger={} records={}", trigger,
             m_records.size() - first);
  for (std::size_t index = first; index < m_records.size(); ++index)
  {
    const auto& record = m_records[index];
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGWARNING,
               "STAGE5-GPU-STAGE snapshot work={} handle=slot {}:{} identity={}:{}:{} "
               "upload={} render={} presenter={} sourceTex={} targetTex={} targetFbo={} presenterTex={} "
               "presenterFbo={}",
               record.work.workGeneration, record.work.slot.index, record.work.slot.generation,
               record.presentation.epoch, record.presentation.sequence,
               record.presentation.timelineGeneration, GpuStageFenceStateName(record.upload.state),
               GpuStageFenceStateName(record.render.state),
               GpuStageFenceStateName(record.presenter.state), TextureIds(record.sourceTextures),
               record.targetTexture, record.targetFramebuffer, record.presenterTexture,
               record.presenterFramebuffer);
  }
}

void CLibplaceboGpuStageFenceTrace::Reset()
{
  for (auto& record : m_records)
  {
    Destroy(record.upload);
    Destroy(record.render);
    Destroy(record.presenter);
  }
  m_records.clear();
  m_lastResetStatus = GL_NO_ERROR;
}

std::vector<GpuStageFenceRecordSnapshot> CLibplaceboGpuStageFenceTrace::SnapshotsForTest() const
{
  std::vector<GpuStageFenceRecordSnapshot> snapshots;
  snapshots.reserve(m_records.size());
  for (const auto& record : m_records)
  {
    snapshots.push_back({record.work, record.presentation, record.upload.state, record.render.state,
                         record.presenter.state, record.sourceTextures, record.targetTexture,
                         record.targetFramebuffer, record.presenterTexture,
                         record.presenterFramebuffer});
  }
  return snapshots;
}

} // namespace KODI::VIDEO::LIBPLACEBO
