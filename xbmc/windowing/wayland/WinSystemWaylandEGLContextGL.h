/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "WinSystemWaylandEGLContext.h"
#include "cores/VideoPlayer/VideoRenderers/FrameBufferObject.h"
#include "rendering/gl/GuiCompositeShaderGL.h"
#include "rendering/gl/RenderSystemGL.h"
#include "utils/EGLUtils.h"
#include "windowing/GuiSdrPeakLuminance.h"

#include <atomic>
#include <memory>
#include <optional>

#include <libplacebo/log.h>
#include <libplacebo/opengl.h>
#include <libplacebo/renderer.h>
#ifdef HAVE_LIBPLACEBO
#include <libplacebo/log.h>
#include <libplacebo/opengl.h>
#include <libplacebo/renderer.h>
#endif

namespace KODI
{
namespace WINDOWING
{
namespace WAYLAND
{

class CVaapiProxy;

class CWinSystemWaylandEGLContextGL : public CWinSystemWaylandEGLContext, public CRenderSystemGL
{
public:
  static void Register();
  static std::unique_ptr<CWinSystemBase> CreateWinSystem();

  // Implementation of CWinSystemBase via CWinSystemWaylandEGLContext
  CRenderSystemBase *GetRenderSystem() override { return this; }
  bool InitWindowSystem() override;
  bool SetGuiCompositing(int colorTransfer) override;
  KODI::VIDEO::GuiCompositePreparationProducerSnapshot
  GetOutputPreparationGuiSnapshot() const override;
  [[nodiscard]] static KODI::VIDEO::GuiCompositeEncoding
  ResolveOutputPreparationGuiEncoding(bool hdrComposite);
  bool BeginGuiComposite(bool guiWillRender) override;
  void EndGuiComposite() override;
  void CompositeGui() override;
  bool IsHdrComposite() const override
  {
    return m_guiCompositingRequested.load(std::memory_order_acquire);
  }
  pl_gpu GetPlaceboGpu() const { return m_placeboGL ? m_placeboGL->gpu : nullptr; }
  pl_renderer GetPlaceboRenderer() const { return m_placeboRenderer; }

protected:
  bool CreateContext() override;
  void OnContextCreated() override;
  void OnContextDestroying() override;
  void SetContextSize(CSizeInt size) override;
  void SetVSyncImpl(bool enable) override;
  void PresentRenderImpl(bool rendered) override;
  struct delete_CVaapiProxy
  {
    void operator()(CVaapiProxy* p) const;
  };

  std::unique_ptr<CVaapiProxy, delete_CVaapiProxy> m_vaapiProxy;

 private:
   bool BeginOutputPreparationGuiLifetime(
       KODI::VIDEO::GuiCompositeEncoding encoding);
   bool PublishOutputPreparationGuiAvailable(
       KODI::VIDEO::GuiCompositeEncoding encoding,
       KODI::VIDEO::OutputColorRange range);
   void RetireOutputPreparationGuiLifetime();
   KODI::WINDOWING::GuiSdrPeakLuminance ResolveCurrentGuiSdrPeakLuminance();

   // SetGuiCompositing may be called by the video thread. It publishes only
   // the requested contract state; all GL-backed state is applied by the
   // process/render thread in BeginGuiComposite.
   std::atomic_bool m_guiCompositingRequested{false};

   // Process/render-thread-owned applied state.
   bool m_guiCompositing{false};
   bool m_compositeShaderAttempted{false};
   std::optional<KODI::VIDEO::OutputColorRange> m_guiCompositeRange;
   KODI::VIDEO::GuiCompositePreparationProducerOwner m_outputPreparationGuiOwner;

   CFrameBufferObject m_guiFbo;
   int m_guiFboWidth{0};
   int m_guiFboHeight{0};
   bool m_guiFboClean{false};
   bool m_guiWillRender{true};
   std::unique_ptr<CGuiCompositeShaderGL> m_compositeShader;
   std::optional<KODI::WINDOWING::GuiSdrPeakLuminance> m_guiSdrPeakDiagnostic;
   pl_log m_placeboLog{nullptr};
   pl_opengl m_placeboGL{nullptr};
   pl_renderer m_placeboRenderer{nullptr};
};

} // namespace WAYLAND
} // namespace WINDOWING
} // namespace KODI
