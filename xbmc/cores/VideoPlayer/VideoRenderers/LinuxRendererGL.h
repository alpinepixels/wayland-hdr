/*
 *  Copyright (C) 2007-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "BaseRenderer.h"
#include "ColorManager.h"
#include "FrameBufferObject.h"
#include "RenderInfo.h"
#include "VideoColorRenderDiagnostics.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoFrameIdentity.h"
#include "cores/VideoPlayer/VideoColorRenderExecution.h"
#include "cores/VideoSettings.h"
#include "utils/Geometry.h"

#include <vector>

#include <libavutil/dovi_meta.h>
#include <libplacebo/colorspace.h>
#include <libplacebo/renderer.h>

#include "system_gl.h"

extern "C"
{
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/pixdesc.h>
}

class CRenderSystemGL;

class CTexture;
namespace Shaders
{
namespace GL
{
class BaseYUV2RGBGLSLShader;
class BaseVideoFilterShader;
} // namespace GL
} // namespace Shaders

enum RenderMethod
{
  RENDER_GLSL=0x01,
  RENDER_CUSTOM=0x02
};

enum RenderQuality
{
  RQ_LOW=1,
  RQ_SINGLEPASS,
  RQ_MULTIPASS,
};

#define FIELD_FULL 0
#define FIELD_TOP 1
#define FIELD_BOT 2

class CLinuxRendererGL : public CBaseRenderer
{
public:
  CLinuxRendererGL();
  ~CLinuxRendererGL() override;

  static CBaseRenderer* Create(CVideoBuffer *buffer);
  static bool Register();
  static KODI::VIDEO::RendererColorCapabilities GetProgressiveColorCapabilities();
  static KODI::VIDEO::RendererColorCapabilities GetDirectOnlyColorCapabilities();

  // Player functions
  bool Configure(const VideoPicture &picture, float fps, unsigned int orientation) override;
  bool IsConfigured() override { return m_bConfigured; }
  KODI::VIDEO::RendererColorCapabilities GetColorCapabilities() const override;
  KODI::VIDEO::VideoRenderTargetPreparationProducerSnapshot
  GetOutputPreparationRenderTargetSnapshot() const override;
  void PrepareQualifiedOutputRenderTarget(const RenderFrameHandle& handle) override;
  void AddVideoPicture(const VideoPicture &picture, int index) override;
  void AddVideoPicture(const VideoPicture& picture, int index, uint64_t generation) override;
  void AddVideoPicture(const VideoPicture& picture,
                       const RenderFrameHandle& handle) override;
  RendererSubmissionResult SubmitVideoPicture(const VideoPicture& picture,
                                              const RenderFrameHandle& handle) override;
  RendererSubmissionResult SubmitVideoPicture(
      const VideoPicture& picture,
      const RenderFrameHandle& handle,
      const KODI::VIDEO::VideoColorRenderRequest& colorRequest) override;
  KODI::VIDEO::RendererQualifiedExecutionAdmission AdmitQualifiedExecution(
      const KODI::VIDEO::VideoColorRenderRequest& colorRequest) const override;
  KODI::VIDEO::RendererQualifiedExecutionClass GetQualifiedExecutionClass() const override
  {
    return KODI::VIDEO::RendererQualifiedExecutionClass::MODERN_QUALIFIED_EXECUTOR;
  }
  KODI::VIDEO::ColorOutputSignalSubmissionStatus SubmitColorOutputSignal(
      const KODI::VIDEO::VideoOutputColorState& output) override;
  bool IsColorRenderRequestCurrent(const RenderFrameHandle& handle,
                                   const VideoPictureIdentity& identity) const;
  std::optional<KODI::VIDEO::VideoColorRenderResult> GetColorRenderResult(
      const RenderFrameHandle& handle, const VideoPictureIdentity& identity) const;
  void UnInit() override;
  RendererFlushResult FlushWithDisposition(bool saveBuffers) override;
  void SetBufferSize(int numBuffers) override { m_NumYUVBuffers = numBuffers; }
  void ReleaseBuffer(int idx) override;
  bool ReleaseBuffer(int idx, uint64_t generation) override;
  bool ReleaseBuffer(const RenderFrameHandle& handle) override;
  RendererReleaseStatus TryReleaseBuffer(const RenderFrameHandle& handle) override;
  bool IsPictureIdentityCurrent(int idx, const VideoPictureIdentity& identity) const override;
  bool IsPictureIdentityCurrent(
      const RenderFrameHandle& handle,
      const VideoPictureIdentity& identity) const override;
  void RenderUpdate(int index, int index2, bool clear, unsigned int flags, unsigned int alpha) override;
  void RenderUpdate(const RenderFrameHandle& handle,
                    const RenderFrameHandle& handle2,
                    bool clear,
                    unsigned int flags,
                    unsigned int alpha) override;
  void Update() override;
  bool RenderCapture(int index, CRenderCapture* capture) override;
  bool RenderCapture(const RenderFrameHandle& handle,
                     CRenderCapture* capture) override;
  CRenderCapture* GetRenderCapture() override;
  CRenderInfo GetRenderInfo() override;
  DEBUG_INFO_VIDEO GetDebugInfo(int idx) override;
  DEBUG_INFO_VIDEO GetDebugInfo(
      const RenderFrameHandle& handle) override;
  bool ConfigChanged(const VideoPicture &picture) override;

  // Feature support
  bool SupportsMultiPassRendering() override;
  bool Supports(ERENDERFEATURE feature) const override;
  bool Supports(ESCALINGMETHOD method) const override;

  bool IsGuiLayer() override;
  bool VideoBypassesFramebuffer() override { return false; }

protected:

  // Shared by qualified admission and submission. The caller supplies the
  // lifecycle-owner binding; this renderer never manufactures one.
  static KODI::VIDEO::RendererQualifiedExecutionAdmission EvaluateQualifiedExecutionAdmission(
      const KODI::VIDEO::VideoColorRenderRequest& colorRequest,
      uint64_t rendererExecutionGeneration);
  static bool HasExactQualifiedExecutionBinding(
      const KODI::VIDEO::VideoColorRenderRequest& colorRequest,
      const RenderFrameHandle& handle,
      const VideoPictureIdentity& identity,
      uint64_t rendererExecutionGeneration);
  static bool CanExecuteRetainedQualifiedRequest(
      const KODI::VIDEO::VideoColorRenderRequest& colorRequest,
      const RenderFrameHandle& handle,
      const VideoPictureIdentity& identity,
      uint64_t rendererExecutionGeneration);

  bool Render(unsigned int flags, int renderBuffer);
  void ClearBackBuffer();
  void ClearBackBufferQuad();
  void DrawBlackBars();

  bool ValidateRenderer();
  virtual bool ValidateRenderTarget();
  virtual void LoadShaders(int field=FIELD_FULL);
  void SetTextureFilter(GLenum method);
  void UpdateVideoFilter();
  void CheckVideoParameters(int index);
  AVColorPrimaries GetSrcPrimaries(AVColorPrimaries srcPrimaries, unsigned int width, unsigned int height);

  // textures
  virtual bool UploadTexture(int index);
  virtual void DeleteTexture(int index);
  virtual bool CreateTexture(int index);

  bool UploadPlanarYUVTexture(int index);
  void DeletePlanarYUVTexture(int index);
  bool CreatePlanarYUVTexture(int index);

  bool UploadNV12Texture(int index);
  void DeleteNV12Texture(int index);
  bool CreateNV12Texture(int index);

  bool UploadPackedYUVTexture(int index);
  void DeletePackedYUVTexture(int index);
  bool CreatePackedYUVTexture(int index);

  void CalculateTextureSourceRects(int source, int num_planes);

  // renderers
  void RenderToFBO(int renderBuffer, int field, bool weave = false);
  void RenderFromFBO();
  void RenderSinglePass(int renderBuffer, int field);
  void RenderSinglePassLegacy(int renderBuffer, int field); // single pass glsl renderer

   void RenderRGB(int renderBuffer, int field);      // render using vdpau/vaapi hardware
  void RenderProgressiveWeave(int renderBuffer, int field); // render using vdpau hardware

  struct CYuvPlane;
  struct CPictureBuffer;

  void BindPbo(CPictureBuffer& buff);
  void UnBindPbo(CPictureBuffer& buff);
  void LoadPlane(CYuvPlane& plane, int type,
                 unsigned width,  unsigned height,
                 int stride, int bpp, void* data);
  void GetPlaneTextureSize(CYuvPlane& plane);
  GLint GetInternalFormat(GLint format, int bpp);

  // hooks for HwDec Renderer
  virtual bool LoadShadersHook() { return false; }
  virtual bool RenderHook(int idx) { return false; }
  virtual void AfterRenderHook(int idx, uint64_t generation) {}
  virtual bool CanSaveBuffers() { return true; }

  struct
  {
    CFrameBufferObject fbo;
    float width, height;
  } m_fbo;

  GLint m_intermediateFormat{GL_RGBA8};
  GLint m_intermediateType{GL_UNSIGNED_BYTE};
  bool m_intermediateGammaCorrection{false};

  int m_iYUVRenderBuffer = 0;
  int m_NumYUVBuffers = 0;

  bool m_bConfigured = false;
  bool m_bValidated = false;
  GLenum m_textureTarget = GL_TEXTURE_2D;
  int m_renderMethod = RENDER_GLSL;
  RenderQuality m_renderQuality = RQ_SINGLEPASS;
  CRenderSystemGL *m_renderSystem = nullptr;

  // Raw data used by renderer
  int m_currentField = FIELD_FULL;
  bool m_reloadShaders = false;

  struct CYuvPlane
  {
    GLuint id;
    GLuint pbo;
    CRect rect;
    float width;
    float height;
    unsigned texwidth;
    unsigned texheight;
    //pixels per texel
    unsigned pixpertex_x;
    unsigned pixpertex_y;
  };

  struct CPictureBuffer
  {
    CPictureBuffer();
    ~CPictureBuffer() = default;

    CYuvPlane fields[MAX_FIELDS][YuvImage::MAX_PLANES];
    YuvImage image;
    GLuint pbo[3]; // one pbo for 3 planes

    CVideoBuffer *videoBuffer;
    VideoPictureIdentity identity;
    uint64_t sourcePacketSequence{0};
    uint64_t generation{0};
    bool loaded;

    AVColorPrimaries m_srcPrimaries;
    AVColorSpace m_srcColSpace;
    AVColorTransferCharacteristic m_srcColTransfer;

    int m_srcBits = 8;
    int m_srcTextureBits = 8;
    bool m_srcFullRange;

    bool hasDisplayMetadata = false;
    AVMasteringDisplayMetadata displayMetadata;
    bool hasLightMetadata = false;
    AVContentLightMetadata lightMetadata;
    bool hasDoviMetadata{false};
    float doviMaxPqY{0.0f};
    std::vector<uint8_t> doviRpuData;
    std::vector<uint8_t> doviMetadataBlob;
    std::optional<KODI::VIDEO::VideoColorRenderRequest> colorRequest;
    std::optional<KODI::VIDEO::VideoColorRenderResult> colorRenderResult;
    KODI::VIDEO::RENDERER::ColorRenderDiagnosticState colorDiagnostics;
    pl_dovi_metadata plDoviMetadata{};
  };

  static void CopyFrameMetadata(CPictureBuffer& buffer, const VideoPicture& picture);
  virtual KODI::VIDEO::VideoColorImportedLayout GetColorImportedLayout(
      const VideoPicture& picture) const;

  // RenderUpdate is built on GL-only configurations as well. Keep the
  // presentation-suppression guard independent of libplacebo so the shared
  // final-draw boundary remains structurally available there (and false).
  bool m_preparingQualifiedOutputTarget{false};

#ifdef HAVE_LIBPLACEBO
  enum class LibplaceboRenderMode
  {
    Auto,
    ForceLibplacebo,
    ForceLegacy
  };

  LibplaceboRenderMode GetLibplaceboRenderMode() const;
  virtual bool UseLibplaceboVUChroma() const { return false; }
  virtual int GetLibplaceboSourcePlanes() const { return 3; }
  virtual int GetLibplaceboBitShift(const CPictureBuffer& buf) const { return 0; }
  void DeleteLibplaceboTarget(int index);
  bool BeginOutputPreparationRenderTargetLifetime(
      KODI::VIDEO::OutputEncoding encoding);
  bool PublishOutputPreparationRenderTargetAvailable(
      KODI::VIDEO::OutputEncoding encoding,
      uint32_t allocationWidth,
      uint32_t allocationHeight);
  void RetireOutputPreparationRenderTargetLifetime();
  bool ShouldRenderWithLibplacebo(const CPictureBuffer& buf) const;
  bool ShouldExecuteQualifiedColorRequest(const CPictureBuffer& buf) const;
  bool BuildLibplaceboSourceFrame(CPictureBuffer& buf,
                                  CYuvPlane (&planes)[YuvImage::MAX_PLANES],
                                  pl_tex (&wrapped)[3],
                                  pl_frame& image);
  bool BuildLibplaceboTargetFrame(const CPictureBuffer& buf,
                                  CYuvPlane (&planes)[YuvImage::MAX_PLANES],
                                  pl_tex targetWrapped,
                                  pl_frame& target) const;
  bool RenderWithLibplacebo(int index,
                            CPictureBuffer& buf,
                            CYuvPlane (&planes)[YuvImage::MAX_PLANES]);
  void PreparePeakDetectionTemporalState(
      pl_renderer renderer,
      const std::optional<KODI::VIDEO::VideoColorRenderRequest>& request,
      const VideoPictureIdentity& identity,
      bool peakDetectionEnabled);
  KODI::VIDEO::VideoColorRenderResult ExecuteColorRenderRequest(
      int index, CPictureBuffer& buf, CYuvPlane (&planes)[YuvImage::MAX_PLANES]);
  bool RenderLibplaceboTarget(int index);
  void LogColorRequest(CPictureBuffer& buf);
  void LogColorExecution(CPictureBuffer& buf,
                         KODI::VIDEO::VideoColorRenderStatus status,
                         KODI::VIDEO::RENDERER::ColorExecutionReason reason,
                         KODI::VIDEO::RENDERER::ColorExecutionStage stage);
  void LogColorCache(CPictureBuffer& buf,
                     KODI::VIDEO::RENDERER::ColorCacheEvent event,
                     const char* mismatch);
  void LogColorComposite(CPictureBuffer& buf, KODI::VIDEO::RENDERER::ColorCompositeStage stage);
  void LogColorSpaceContract(const CPictureBuffer& buf,
                             const pl_frame& image,
                             const pl_frame& target,
                             bool reshapeAttached,
                             uint64_t reshapeHash,
                             KODI::VIDEO::RENDERER::ColorMapFunctionDiagnostic colorMapFunction);

  KODI::VIDEO::VideoRenderTargetPreparationProducerOwner
      m_outputPreparationRenderTargetProducer;
  GLuint m_plTargetTex[NUM_BUFFERS] = {};
  GLuint m_plTargetFbo[NUM_BUFFERS] = {};
  int m_plTargetWidth[NUM_BUFFERS] = {};
  int m_plTargetHeight[NUM_BUFFERS] = {};
  uint64_t m_plTargetGeneration[NUM_BUFFERS] = {};
  std::optional<KODI::VIDEO::VideoColorTargetCacheKey> m_plTargetCacheKey[NUM_BUFFERS];
  bool m_plTargetValid[NUM_BUFFERS] = {};
  bool m_sourceTextureReadThisRender[NUM_BUFFERS] = {};
  GLuint m_plTargetSourceTex[NUM_BUFFERS][3] = {};
  int m_plTargetSourcePlanes[NUM_BUFFERS] = {};
  uint64_t m_plExecutionContextGeneration{1};
  pl_gpu m_plQualifiedGpu{nullptr};
  pl_renderer m_plQualifiedRenderer{nullptr};
  std::optional<bool> m_plPeakDetectionEnabled;
  std::optional<VideoPictureIdentity> m_plPeakDetectionSource;
  uint64_t m_plPeakDetectionSettingsGeneration{};
  KODI::VIDEO::VideoColorRenderStatus m_lastColorRenderFailure{
      KODI::VIDEO::VideoColorRenderStatus::RENDER_FAILURE};
  KODI::VIDEO::RENDERER::ColorExecutionReason m_lastColorExecutionReason{
      KODI::VIDEO::RENDERER::ColorExecutionReason::NONE};
  KODI::VIDEO::RENDERER::ColorExecutionStage m_lastColorExecutionStage{
      KODI::VIDEO::RENDERER::ColorExecutionStage::LIBPLACEBO_RENDER};
  KODI::VIDEO::RENDERER::ColorExecutionRateState m_colorExecutionRateState;
  std::optional<KODI::VIDEO::RENDERER::ColorSpaceContractDiagnostic> m_colorSpaceContractDiagnostic;
#endif

  // YUV decoder textures
  // field index 0 is full image, 1 is odd scanlines, 2 is even scanlines
  CPictureBuffer m_buffers[NUM_BUFFERS];

  Shaders::GL::BaseYUV2RGBGLSLShader* m_pYUVShader = nullptr;
  Shaders::GL::BaseVideoFilterShader* m_pVideoFilterShader = nullptr;
  ESCALINGMETHOD m_scalingMethod = VS_SCALINGMETHOD_LINEAR;
  ESCALINGMETHOD m_scalingMethodGui = VS_SCALINGMETHOD_MAX;
  bool m_useDithering;
  unsigned int m_ditherDepth;
  bool m_fullRange;
  AVColorPrimaries m_srcPrimaries;
  bool m_toneMap = false;
  ETONEMAPMETHOD m_toneMapMethod = VS_TONEMAPMETHOD_OFF;
  bool m_passthroughHDR = false;
  bool m_hdrFboActive{false};
  bool m_pboSupported = true;
  bool m_pboUsed = false;
  bool m_nonLinStretch = false;
  bool m_nonLinStretchGui = false;
  float m_pixelRatio = 0.0f;
  CRect m_lastViewRect;
  CRect m_lastSourceRect;

  // color management
  std::unique_ptr<CColorManager> m_ColorManager;
  GLuint m_tCLUTTex;
  uint16_t *m_CLUT;
  int m_CLUTsize;
  int m_cmsToken;
  bool m_cmsOn;

  bool LoadCLUT();
  void DeleteCLUT();
};
