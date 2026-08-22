/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboBackend.h"
#include "LibplaceboImportedResource.h"
#include "LibplaceboRenderWork.h"

#include "system_gl.h"

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include <libplacebo/opengl.h>

namespace KODI::VIDEO::LIBPLACEBO
{

enum class GpuStageFenceState
{
  NONE,
  ISSUED,
  PENDING,
  SIGNALED,
  WAIT_FAILED,
};

struct GpuStageFenceRecordSnapshot
{
  RendererWorkIdentity work;
  VideoPictureIdentity presentation;
  GpuStageFenceState upload{GpuStageFenceState::NONE};
  GpuStageFenceState render{GpuStageFenceState::NONE};
  GpuStageFenceState presenter{GpuStageFenceState::NONE};
  std::vector<unsigned int> sourceTextures;
  unsigned int targetTexture{};
  unsigned int targetFramebuffer{};
  unsigned int presenterTexture{};
  unsigned int presenterFramebuffer{};
};

struct OpenGLGpuStageFenceApi
{
  GLsync (*fenceSync)(GLenum condition, GLbitfield flags){};
  GLenum (*clientWaitSync)(GLsync sync, GLbitfield flags, GLuint64 timeout){};
  void (*deleteSync)(GLsync sync){};
  GLenum (*graphicsResetStatus)(){};
  unsigned int (*unwrap)(pl_gpu, pl_tex, unsigned int*, int*, unsigned int*){};
};

/*! \brief Default-off, observational GPU command-stream stage ledger.
 *
 * It owns diagnostic GLsync objects only. It never provides completion
 * authority to slots, resources, targets or presentation transactions.
 */
class CLibplaceboGpuStageFenceTrace
{
public:
  explicit CLibplaceboGpuStageFenceTrace(OpenGLGpuStageFenceApi api = {},
                                         std::size_t capacity = 64);
  ~CLibplaceboGpuStageFenceTrace();

  CLibplaceboGpuStageFenceTrace(const CLibplaceboGpuStageFenceTrace&) = delete;
  CLibplaceboGpuStageFenceTrace& operator=(const CLibplaceboGpuStageFenceTrace&) = delete;

  [[nodiscard]] static bool IsEnabled();

  void IssueUploadFence(const LibplaceboBackendSnapshot& backend,
                        const RendererWorkIdentity& work,
                        const VideoPictureIdentity& presentation,
                        const std::vector<const LibplaceboImportedResourceBundle*>& sources);
  void IssueRenderFence(const LibplaceboBackendSnapshot& backend,
                        const RendererWorkIdentity& work,
                        const VideoPictureIdentity& presentation,
                        const std::vector<const LibplaceboImportedResourceBundle*>& sources,
                        pl_tex target);
  void IssuePresenterFence(const LibplaceboBackendSnapshot& backend,
                           const RendererWorkIdentity& work,
                           const VideoPictureIdentity& presentation,
                           unsigned int sampledTexture,
                           unsigned int framebuffer);

  void Poll(const LibplaceboBackendSnapshot& backend);
  void Snapshot(std::string_view trigger) const;
  void Reset();

  [[nodiscard]] std::vector<GpuStageFenceRecordSnapshot> SnapshotsForTest() const;

private:
  struct Fence;
  struct Record;

  [[nodiscard]] Record* Find(const RendererWorkIdentity& work);
  [[nodiscard]] Record& GetOrCreate(const RendererWorkIdentity& work,
                                    const VideoPictureIdentity& presentation);
  void Issue(Record& record, Fence& fence, std::string_view stage);
  void PollFence(Record& record, Fence& fence, std::string_view stage);
  void LogUploadParameters(const Record& record) const;
  void EvictIfRequired();
  void Destroy(Fence& fence);
  [[nodiscard]] static bool AllTerminal(const Record& record);
  [[nodiscard]] unsigned int UnwrapTexture(pl_gpu gpu,
                                           pl_tex texture,
                                           unsigned int* framebuffer = nullptr) const;
  void ObserveResetStatus() const;

  OpenGLGpuStageFenceApi m_api;
  std::size_t m_capacity;
  std::vector<Record> m_records;
  mutable GLenum m_lastResetStatus{GL_NO_ERROR};
};

[[nodiscard]] const char* GpuStageFenceStateName(GpuStageFenceState state);

} // namespace KODI::VIDEO::LIBPLACEBO
