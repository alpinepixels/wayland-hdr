#include "VulkanGuiConsumer.h"
#include "utils/VulkanDiagnosticControl.h"

#include "VulkanGuiTargetPool.h"
#include "guilib/Texture.h"
#include "utils/log.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <type_traits>

namespace KODI::RENDERING::VULKAN
{
namespace
{
const char* ConsumerStatusName(VulkanGuiConsumerStatus status) noexcept
{
  switch (status)
  {
    case VulkanGuiConsumerStatus::RECORDED:
      return "RECORDED";
    case VulkanGuiConsumerStatus::PENDING:
      return "PENDING";
    case VulkanGuiConsumerStatus::UNSUPPORTED:
      return "UNSUPPORTED";
    case VulkanGuiConsumerStatus::SOURCE_UNAVAILABLE:
      return "SOURCE_UNAVAILABLE";
    case VulkanGuiConsumerStatus::FAILED:
      return "FAILED";
    case VulkanGuiConsumerStatus::CONTAINED:
      return "CONTAINED";
    case VulkanGuiConsumerStatus::INCOMPLETE:
      return "INCOMPLETE";
  }
  return "UNKNOWN";
}

const char* BlendPolicyName(GUITextureBlendPolicy policy) noexcept
{
  switch (policy)
  {
    case GUITextureBlendPolicy::OPAQUE:
      return "OPAQUE";
    case GUITextureBlendPolicy::ACCUMULATOR_SOURCE_OVER:
      return "ACCUMULATOR_SOURCE_OVER";
    case GUITextureBlendPolicy::HDR_SOURCE_OVER:
      return "HDR_SOURCE_OVER";
  }
  return "UNKNOWN";
}

const char* PrimitiveName(GUITextureDrawDiagnosticPrimitive primitive) noexcept
{
  switch (primitive)
  {
    case GUITextureDrawDiagnosticPrimitive::TEXTURED_GEOMETRY:
      return "TEXTURED_GEOMETRY";
    case GUITextureDrawDiagnosticPrimitive::SOLID_COLOR_GEOMETRY:
      return "SOLID_COLOR_GEOMETRY";
    case GUITextureDrawDiagnosticPrimitive::FONT_GLYPHS:
      return "FONT_GLYPHS";
  }
  return "UNKNOWN";
}

bool PointInTriangle(float px,
                     float py,
                     const GUITextureDrawVertex& a,
                     const GUITextureDrawVertex& b,
                     const GUITextureDrawVertex& c) noexcept
{
  const auto cross = [](float ax, float ay, float bx, float by, float cx, float cy)
  { return (bx - ax) * (cy - ay) - (by - ay) * (cx - ax); };
  const float d1 = cross(a.x, a.y, b.x, b.y, px, py);
  const float d2 = cross(b.x, b.y, c.x, c.y, px, py);
  const float d3 = cross(c.x, c.y, a.x, a.y, px, py);
  return (d1 >= 0.0F && d2 >= 0.0F && d3 >= 0.0F) || (d1 <= 0.0F && d2 <= 0.0F && d3 <= 0.0F);
}

bool DrawCovers(const GUITextureDrawItem& item, float x, float y) noexcept
{
  if (item.hasClip &&
      !(x >= item.clip.x1 && x < item.clip.x2 && y >= item.clip.y1 && y < item.clip.y2))
    return false;
  for (const auto& quad : item.quads)
  {
    const auto& v = quad.vertices;
    if (PointInTriangle(x, y, v[0], v[1], v[2]) || PointInTriangle(x, y, v[2], v[3], v[0]))
      return true;
  }
  return false;
}

template<typename T>
uintptr_t HandleValue(T handle) noexcept
{
  if constexpr (std::is_pointer_v<T>)
    return reinterpret_cast<uintptr_t>(handle);
  else
    return static_cast<uintptr_t>(handle);
}
} // namespace

VulkanGuiConsumer::VulkanGuiConsumer(VulkanGuiTextureResolver& resolver,
                                     std::unique_ptr<VulkanOffscreenTarget> target,
                                     std::unique_ptr<VulkanGuiPipelineSet> pipelines,
                                     VkPhysicalDevice physicalDevice,
                                     VkDevice device,
                                     VulkanCommandPool& commandPool,
                                     VulkanCompletionAuthority& completion,
                                     GraphicsExecutionContextIdentity identity,
                                     VulkanGuiGeometryNativeApi geometryApi,
                                     VulkanGuiOffscreenDrawNativeApi api,
                                     VulkanDeferredRetirement* retirement)
  : m_association(resolver),
    m_frame(std::move(target),
            std::move(pipelines),
            physicalDevice,
            device,
            commandPool,
            completion,
            identity,
            geometryApi,
            api,
            retirement)
{
}

VulkanGuiFrameStatus VulkanGuiConsumer::BeginFrame() noexcept
{
  return BeginFrame(false);
}

VulkanGuiFrameStatus VulkanGuiConsumer::BeginInitialMaterializationFrame(
    VulkanGuiTargetPool& pool) noexcept
{
  const auto acquire = pool.AcquireForGui(m_frame);
  if (acquire != VulkanGuiTargetPoolStatus::ACQUIRED)
    return VulkanGuiFrameStatus::TARGET_NOT_READY;
  return BeginFrame(true);
}

VulkanGuiFrameStatus VulkanGuiConsumer::BeginFrame(bool initialMaterialization) noexcept
{
  m_transaction = {};
  m_frameEnded = false;
  m_materializationComplete = true;
  m_drawItemCount = 0;
  m_quadCount = 0;
  m_recordedItemCount = 0;
  m_emptyNoOpCount = 0;
  m_statusCounts = {};
  m_recordedItems.clear();
  m_pixelProbeCandidates.clear();
  m_pixelProbeSelection.reset();
  if (m_diagnosticFrameSequence != std::numeric_limits<std::uint64_t>::max())
    ++m_diagnosticFrameSequence;
  return initialMaterialization ? m_frame.BeginInitialMaterializationFrame()
                               : m_frame.BeginFrame();
}

VulkanGuiFrameStatus VulkanGuiConsumer::BeginFrame(VulkanGuiTargetPool& pool) noexcept
{
  const auto acquire = pool.AcquireForGui(m_frame);
  if (acquire != VulkanGuiTargetPoolStatus::ACQUIRED)
    return VulkanGuiFrameStatus::TARGET_NOT_READY;
  return BeginFrame();
}

VulkanGuiConsumerStatus VulkanGuiConsumer::ResolveStatus(
    VulkanGuiTextureResolveStatus status) const noexcept
{
  switch (status)
  {
    case VulkanGuiTextureResolveStatus::PENDING:
      return VulkanGuiConsumerStatus::PENDING;
    case VulkanGuiTextureResolveStatus::INVALID_SOURCE:
      return VulkanGuiConsumerStatus::SOURCE_UNAVAILABLE;
    case VulkanGuiTextureResolveStatus::UNSUPPORTED:
      return VulkanGuiConsumerStatus::UNSUPPORTED;
    case VulkanGuiTextureResolveStatus::CONTAINED:
      return VulkanGuiConsumerStatus::CONTAINED;
    case VulkanGuiTextureResolveStatus::READY:
      return VulkanGuiConsumerStatus::RECORDED;
    case VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE:
      return VulkanGuiConsumerStatus::FAILED;
  }
  return VulkanGuiConsumerStatus::FAILED;
}

VulkanGuiConsumerStatus VulkanGuiConsumer::ConsumeDrawItem(const GUITextureDrawItem& item) noexcept
{
  ++m_drawItemCount;
  m_quadCount += item.quads.size();
  const auto itemOrdinal = m_drawItemCount;
  if (item.quads.empty())
    ++m_emptyNoOpCount;
  auto finish = [this, &item, itemOrdinal](VulkanGuiConsumerStatus status,
                                           const char* reason = "status_branch",
                                           int resolverStatus = -1, bool materializedNoOp = false)
  {
    ++m_statusCounts[static_cast<std::size_t>(status)];
    if (status != VulkanGuiConsumerStatus::RECORDED && !materializedNoOp)
    {
      m_materializationComplete = false;
      const auto* texture = item.texture;
      const auto source = texture ? texture->SourceIdentity() : GUITextureSourceIdentity{};
      const auto snapshotIdentity = texture ? m_association.SnapshotIdentity(source) : 0;
      const auto* pixels = texture ? texture->GetPixels() : nullptr;
      const auto textureWidth = texture ? texture->GetTextureWidth() : 0;
      const auto textureHeight = texture ? texture->GetTextureHeight() : 0;
      float minX = 0.0f;
      float minY = 0.0f;
      float maxX = 0.0f;
      float maxY = 0.0f;
      bool hasBounds = false;
      for (const auto& quad : item.quads)
      {
        for (const auto& vertex : quad.vertices)
        {
          if (!hasBounds)
          {
            minX = maxX = vertex.x;
            minY = maxY = vertex.y;
            hasBounds = true;
          }
          else
          {
            minX = std::min(minX, vertex.x);
            minY = std::min(minY, vertex.y);
            maxX = std::max(maxX, vertex.x);
            maxY = std::max(maxY, vertex.y);
          }
        }
      }
      const auto alpha = static_cast<unsigned int>((item.color >> 24) & 0xff);
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-GUI-DRAW phase=ITEM_RESULT frameSequence={} targetFrameGeneration={} "
          "itemOrdinal={} "
          "primitive={} windowId={} controlId={} parentControlId={} controlType={} "
          "status={} reason={} blendPolicy={} "
          "texturePtr={} textureSourceInstance={} textureGeneration={} snapshotIdentity={} "
          "sourceKind={} sourceReadyForSnapshot={} pixels={} textureExtent={}x{} imageExtent={}x{} "
          "pitch={} format={} swizzle={} scaling={} mipmapped={} diffusePtr={} "
          "quadCount={} vertexCount={} boundsValid={} bounds=({},{}..{}, {}) "
          "hasClip={} clip=({},{}..{}, {}) alpha={} resolverStatus={}",
          m_diagnosticFrameSequence, m_frame.FrameGeneration(), itemOrdinal,
          PrimitiveName(item.diagnosticPrimitive), item.diagnosticWindowId,
          item.diagnosticControlId, item.diagnosticParentControlId, item.diagnosticControlType,
          ConsumerStatusName(status), reason, BlendPolicyName(item.blendPolicy),
          static_cast<const void*>(texture), source.instance.value, source.generation.value,
          snapshotIdentity, texture ? "CTexture" : "NONE",
          texture && pixels && textureWidth != 0 && textureHeight != 0,
          pixels ? "non-null" : "null", textureWidth, textureHeight,
          texture ? texture->GetWidth() : 0, texture ? texture->GetHeight() : 0,
          texture ? texture->GetPitch() : 0, texture ? static_cast<int>(texture->GetFormat()) : -1,
          texture ? static_cast<int>(texture->GetSwizzle()) : -1,
          texture ? static_cast<int>(texture->GetScalingMethod()) : -1,
          texture ? texture->IsMipmapped() : false, static_cast<const void*>(item.diffuse),
          item.quads.size(), item.quads.size() * 4, hasBounds, minX, minY, maxX, maxY, item.hasClip,
          item.clip.x1, item.clip.y1, item.clip.x2, item.clip.y2, alpha, resolverStatus);
    }
    else if (status == VulkanGuiConsumerStatus::RECORDED)
      ++m_recordedItemCount;
    return status;
  };
  if (m_frame.State() != VulkanGuiFrameExecutorState::RECORDING)
    return finish(VulkanGuiConsumerStatus::FAILED, "executor_not_recording");
  // An item with no geometry is explicitly a legitimate no-op. A non-empty
  // item without a source texture is not materialized and must invalidate this
  // frame even though no draw command can be recorded for it.
  if (item.quads.empty())
    return finish(VulkanGuiConsumerStatus::RECORDED);
  if (item.diffuse)
    return finish(VulkanGuiConsumerStatus::UNSUPPORTED, "diffuse_texture_unsupported");
  if (item.blendPolicy == GUITextureBlendPolicy::HDR_SOURCE_OVER)
    return finish(VulkanGuiConsumerStatus::UNSUPPORTED, "hdr_source_over_unsupported");

  for (const auto& quad : item.quads)
  {
    for (const auto& vertex : quad.vertices)
    {
      if (!std::isfinite(vertex.x) || !std::isfinite(vertex.y) || !std::isfinite(vertex.z) ||
          !std::isfinite(vertex.u) || !std::isfinite(vertex.v))
        return finish(VulkanGuiConsumerStatus::FAILED, "non_finite_vertex");
    }
  }

  // item.color is the final GUI modulation color: CGUITexture has already
  // combined the skin/diffuse alpha, per-texture alpha, and graphics-context
  // transform before producing this draw item. The Vulkan fragment shader
  // multiplies sampled alpha by this exact alpha byte, and the accumulator
  // source-over pipeline uses that fragment alpha as its RGB source factor.
  // Exact zero therefore contributes neither RGB nor alpha, independent of
  // the sampled primary texels. Keep this after structural validation and
  // reject unsupported secondary/HDR paths above; only this proven source-over
  // no-op is allowed to bypass source resolution without making the frame
  // incomplete.
  const auto effectiveAlpha = static_cast<std::uint8_t>((item.color >> 24) & 0xff);
  if (item.blendPolicy == GUITextureBlendPolicy::ACCUMULATOR_SOURCE_OVER && effectiveAlpha == 0)
    return finish(VulkanGuiConsumerStatus::CONTAINED, "zero_alpha_source_over_noop", -1, true);

  if (!item.texture)
    return finish(VulkanGuiConsumerStatus::SOURCE_UNAVAILABLE, "texture_pointer_absent");
  if (item.sourceColorDomain != KODI::VIDEO::GuiSourceColorDomain::KodiGuiConvention())
    return finish(VulkanGuiConsumerStatus::UNSUPPORTED, "source_color_domain_unqualified");

  const auto resolved = m_association.Resolve(*item.texture);
  if (resolved.status != VulkanGuiTextureResolveStatus::READY)
  {
    const auto status = ResolveStatus(resolved.status);
    const char* reason = "resolver_status";
    if (resolved.status == VulkanGuiTextureResolveStatus::INVALID_SOURCE)
      reason = "resolver_invalid_source";
    else if (resolved.status == VulkanGuiTextureResolveStatus::PENDING)
      reason = "resolver_pending";
    else if (resolved.status == VulkanGuiTextureResolveStatus::UNSUPPORTED)
      reason = "resolver_unsupported";
    else if (resolved.status == VulkanGuiTextureResolveStatus::CONTAINED)
      reason = "resolver_contained";
    else if (resolved.status == VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE)
      reason = "resolver_failed_pre_issue";
    return finish(status, reason, static_cast<int>(resolved.status));
  }
  if (!resolved.lease.IsValid())
    return finish(VulkanGuiConsumerStatus::FAILED, "resolved_lease_invalid",
                  static_cast<int>(resolved.status));
  const auto snapshot = m_association.Snapshot(item.texture->SourceIdentity());
  if (!snapshot || snapshot->SourceColorDomain() != item.sourceColorDomain)
    return finish(VulkanGuiConsumerStatus::UNSUPPORTED, "texture_snapshot_color_domain_mismatch");

  VulkanGuiDrawRequest request;
  request.color = item.color;
  request.sourceColorDomain = item.sourceColorDomain;
  request.depth = item.depth;
  request.hasClip = item.hasClip;
  request.clip = item.clip;
  request.blendPolicy = item.blendPolicy;
  for (const auto& quad : item.quads)
  {
    for (size_t i = 0; i < request.vertices.size(); ++i)
    {
      request.vertices[i] = {quad.vertices[i].x, quad.vertices[i].y, quad.vertices[i].u,
                             quad.vertices[i].v};
    }
    auto lease = resolved.lease.Clone();
    const auto drawStatus = m_frame.RecordDraw(request, std::move(lease));
    if (drawStatus != VulkanGuiFrameStatus::SUCCESS)
      return finish(VulkanGuiConsumerStatus::FAILED,
                    drawStatus == VulkanGuiFrameStatus::GEOMETRY_CAPACITY_EXHAUSTED
                        ? "geometry_arena_capacity_exhausted"
                        : "record_draw_failed",
                    static_cast<int>(drawStatus));
  }
  const auto recorded = finish(VulkanGuiConsumerStatus::RECORDED);
  if (recorded == VulkanGuiConsumerStatus::RECORDED)
  {
    try
    {
      m_recordedItems.push_back({itemOrdinal, item});
    }
    catch (...)
    {
      // Diagnostics must never alter successful draw recording.
    }
    if (VulkanGuiPixelProbeEnabled() && item.diagnosticWindowId == 12901)
    {
      if (item.quads.empty())
      {
        CLog::Log(LOGINFO,
                  "VULKAN-GUI-PIXEL-PROBE phase=RECORDED_ITEM frameSequence={} "
                  "targetFrameGeneration={} itemOrdinal={} windowId={} controlId={} "
                  "primitive={} quadCount=0 result=NOT_A_PROBE_CANDIDATE",
                  m_diagnosticFrameSequence, m_frame.FrameGeneration(), itemOrdinal,
                  item.diagnosticWindowId, item.diagnosticControlId,
                  PrimitiveName(item.diagnosticPrimitive));
      }
      else
      {
        const auto snapshot = m_association.Snapshot(item.texture->SourceIdentity());
        const auto source = item.texture->SourceIdentity();
        const auto snapshotIdentity = snapshot ? snapshot->Identity() : 0;
        const auto extent = snapshot ? snapshot->Extent() : VkExtent2D{};
        const auto targetExtent = m_frame.TargetExtent();
        const auto& quad = item.quads.front();
        float minX = quad.vertices[0].x, maxX = minX;
        float minY = quad.vertices[0].y, maxY = minY;
        float u = 0.0F, v = 0.0F;
        for (const auto& vertex : quad.vertices)
        {
          minX = std::min(minX, vertex.x);
          maxX = std::max(maxX, vertex.x);
          minY = std::min(minY, vertex.y);
          maxY = std::max(maxY, vertex.y);
          u += vertex.u * 0.25F;
          v += vertex.v * 0.25F;
        }
        std::array<uint8_t, 4> sourceRgba{};
        uint32_t sourceSampleX{};
        uint32_t sourceSampleY{};
        bool sourceRegionNonzero{};
        bool snapshotValid = snapshot && snapshot->IsValid();
        if (snapshotValid)
        {
          sourceSampleX =
              std::min(extent.width - 1,
                       static_cast<uint32_t>(std::clamp(u, 0.0F, 0.999999F) * extent.width));
          sourceSampleY =
              std::min(extent.height - 1,
                       static_cast<uint32_t>(std::clamp(v, 0.0F, 0.999999F) * extent.height));
          const auto offset =
              (static_cast<std::size_t>(sourceSampleY) * extent.width + sourceSampleX) * 4;
          std::copy_n(snapshot->Pixels().data() + offset, 4, sourceRgba.data());
          for (int dy = -1; dy <= 1; ++dy)
          {
            for (int dx = -1; dx <= 1; ++dx)
            {
              const auto nx = static_cast<uint32_t>(
                  std::clamp(static_cast<int64_t>(sourceSampleX) + dx, int64_t{0},
                             static_cast<int64_t>(extent.width - 1)));
              const auto ny = static_cast<uint32_t>(
                  std::clamp(static_cast<int64_t>(sourceSampleY) + dy, int64_t{0},
                             static_cast<int64_t>(extent.height - 1)));
              const auto neighbor = (static_cast<std::size_t>(ny) * extent.width + nx) * 4;
              sourceRegionNonzero |=
                  snapshot->Pixels()[neighbor + 3] != 0 &&
                  (snapshot->Pixels()[neighbor] != 0 || snapshot->Pixels()[neighbor + 1] != 0 ||
                   snapshot->Pixels()[neighbor + 2] != 0);
            }
          }
        }
        const auto alpha = static_cast<unsigned int>((item.color >> 24) & 0xff);
        const auto probeX = static_cast<uint32_t>(std::max(0.0F, std::floor((minX + maxX) * 0.5F)));
        const auto probeY = static_cast<uint32_t>(std::max(0.0F, std::floor((minY + maxY) * 0.5F)));
        CLog::Log(
            LOGINFO,
            "VULKAN-GUI-PIXEL-PROBE phase=RECORDED_ITEM frameSequence={} "
            "targetFrameGeneration={} itemOrdinal={} windowId={} controlId={} "
            "parentControlId={} controlType={} primitive={} blendPolicy={} colorRGBA=0x{:08x} "
            "alpha={} sourceInstance={} sourceGeneration={} snapshotIdentity={} "
            "sourceValid={} sourceTexel=({}, {}) sourcePitch={} "
            "sourceRGBA=({}, {}, {}, {}) sourceRGBA01=({}, {}, {}, {}) "
            "sourceTexelKind=nearest_snapshot_reference sourceRegion3x3Nonzero={} "
            "sourceUV=({}, {}) "
            "sourceExtent={}x{} targetExtent={}x{} quadCount={} textureExtent={}x{} "
            "imageExtent={}x{} format={} swizzle={} "
            "guiResourceGeneration={} textureImageGeneration={} scaling={} mipmapped={} "
            "vertex0=({}, {}, {}, {}) vertex1=({}, {}, {}, {}) "
            "vertex2=({}, {}, {}, {}) vertex3=({}, {}, {}, {}) bounds=({},{}..{}, {}) "
            "hasClip={} descriptorSet={} imageView={} imageLayout={} sampling={} "
            "probeCandidate=one-quad-no-clip-alpha-positive",
            m_diagnosticFrameSequence, m_frame.FrameGeneration(), itemOrdinal,
            item.diagnosticWindowId, item.diagnosticControlId, item.diagnosticParentControlId,
            item.diagnosticControlType, PrimitiveName(item.diagnosticPrimitive),
            BlendPolicyName(item.blendPolicy), static_cast<uint32_t>(item.color), alpha,
            source.instance.value, source.generation.value, snapshotIdentity, snapshotValid,
            sourceSampleX, sourceSampleY, extent.width * 4, sourceRgba[0], sourceRgba[1],
            sourceRgba[2], sourceRgba[3], sourceRgba[0] / 255.0F, sourceRgba[1] / 255.0F,
            sourceRgba[2] / 255.0F, sourceRgba[3] / 255.0F, sourceRegionNonzero, u, v, extent.width,
            extent.height, targetExtent.width, targetExtent.height, item.quads.size(),
            item.texture->GetTextureWidth(), item.texture->GetTextureHeight(),
            item.texture->GetWidth(), item.texture->GetHeight(),
            static_cast<int>(item.texture->GetFormat()),
            static_cast<int>(item.texture->GetSwizzle()), resolved.lease.GuiResourceGeneration(),
            resolved.lease.ImageGeneration(), static_cast<int>(item.texture->GetScalingMethod()),
            item.texture->IsMipmapped(), quad.vertices[0].x, quad.vertices[0].y, quad.vertices[0].u,
            quad.vertices[0].v, quad.vertices[1].x, quad.vertices[1].y, quad.vertices[1].u,
            quad.vertices[1].v, quad.vertices[2].x, quad.vertices[2].y, quad.vertices[2].u,
            quad.vertices[2].v, quad.vertices[3].x, quad.vertices[3].y, quad.vertices[3].u,
            quad.vertices[3].v, minX, minY, maxX, maxY, item.hasClip,
            HandleValue(resolved.lease.DescriptorSet()), HandleValue(resolved.lease.ImageView()),
            static_cast<int>(resolved.lease.ImageLayout()),
            static_cast<int>(resolved.lease.SamplingPolicy()));

        const bool oneQuadTextured =
            item.diagnosticPrimitive == GUITextureDrawDiagnosticPrimitive::TEXTURED_GEOMETRY &&
            item.quads.size() == 1 && item.texture && !item.diffuse && !item.hasClip &&
            alpha >= 192 && snapshotValid && sourceRegionNonzero && sourceRgba[3] > 0 &&
            targetExtent.width != 0 && targetExtent.height != 0 && probeX < targetExtent.width &&
            probeY < targetExtent.height &&
            (PointInTriangle(probeX + 0.5F, probeY + 0.5F, quad.vertices[0], quad.vertices[1],
                             quad.vertices[2]) ||
             PointInTriangle(probeX + 0.5F, probeY + 0.5F, quad.vertices[2], quad.vertices[3],
                             quad.vertices[0])) &&
            (item.blendPolicy == GUITextureBlendPolicy::ACCUMULATOR_SOURCE_OVER);
        if (oneQuadTextured)
        {
          VulkanGuiPixelProbeSelection selection;
          selection.frameSequence = m_diagnosticFrameSequence;
          selection.targetFrameGeneration = m_frame.FrameGeneration();
          selection.itemOrdinal = itemOrdinal;
          selection.windowId = item.diagnosticWindowId;
          selection.controlId = item.diagnosticControlId;
          selection.parentControlId = item.diagnosticParentControlId;
          selection.controlType = item.diagnosticControlType;
          selection.source = source;
          selection.snapshotIdentity = snapshotIdentity;
          selection.sourceExtent = extent;
          selection.sourcePitch = extent.width * 4;
          selection.sourceSampleX = sourceSampleX;
          selection.sourceSampleY = sourceSampleY;
          selection.sourceRegionNonzero = sourceRegionNonzero;
          selection.sampleU = u;
          selection.sampleV = v;
          selection.sampling = snapshot->SamplingPolicy();
          selection.sourceRgba = sourceRgba;
          selection.sourceFormat = static_cast<int>(item.texture->GetFormat());
          selection.sourceSwizzle = static_cast<int>(item.texture->GetSwizzle());
          selection.sourceScaling = static_cast<int>(item.texture->GetScalingMethod());
          selection.textureExtent = {item.texture->GetTextureWidth(),
                                     item.texture->GetTextureHeight()};
          selection.imageExtent = {item.texture->GetWidth(), item.texture->GetHeight()};
          selection.x = probeX;
          selection.y = probeY;
          selection.bounds = {minX, minY, maxX, maxY};
          for (std::size_t i = 0; i < 4; ++i)
          {
            selection.vertices[i * 4] = quad.vertices[i].x;
            selection.vertices[i * 4 + 1] = quad.vertices[i].y;
            selection.vertices[i * 4 + 2] = quad.vertices[i].u;
            selection.vertices[i * 4 + 3] = quad.vertices[i].v;
          }
          try
          {
            m_pixelProbeCandidates.push_back({selection, item});
          }
          catch (...)
          {
            // The optional probe must not affect materialization or publication.
          }
        }
      }
    }
  }
  return recorded;
}

VulkanGuiFrameStatus VulkanGuiConsumer::EndFrame() noexcept
{
  if (m_frameEnded)
    return VulkanGuiFrameStatus::INVALID_STATE;
  const auto status = m_frame.EndFrame(m_transaction);
  SelectPixelProbeCandidate();
  if (status == VulkanGuiFrameStatus::SUCCESS || status == VulkanGuiFrameStatus::NO_WORK)
    m_frameEnded = true;
  if (m_drawItemCount != 0 || !m_materializationComplete)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-GUI-OSD phase=CONSUMER_FRAME status={} executorState={} targetGeneration={} "
              "sequence={} completionToken={} drawItems={} quads={} recordedItems={} "
              "emptyNoOps={} statusRecorded={} statusIncomplete={} statusPending={} "
              "statusUnsupported={} statusSourceUnavailable={} statusFailed={} statusContained={} "
              "materializationComplete={} initialLayout={}",
              static_cast<int>(status), static_cast<int>(m_frame.State()),
              m_transaction.targetGeneration, m_transaction.sequence,
              m_transaction.completionToken.timelineValue, m_drawItemCount, m_quadCount,
              m_recordedItemCount, m_emptyNoOpCount, m_statusCounts[0], m_statusCounts[1],
              m_statusCounts[2], m_statusCounts[3], m_statusCounts[4], m_statusCounts[5],
              m_statusCounts[6], m_materializationComplete,
              static_cast<int>(m_transaction.initialLayout));
  }
  return status;
}

void VulkanGuiConsumer::SelectPixelProbeCandidate() noexcept
{
  for (const auto& candidate : m_pixelProbeCandidates)
  {
    const float px = static_cast<float>(candidate.selection.x) + 0.5F;
    const float py = static_cast<float>(candidate.selection.y) + 0.5F;
    bool coveredByOtherItem = false;
    for (const auto& later : m_recordedItems)
    {
      const bool transparentSourceOver =
          later.item.blendPolicy == GUITextureBlendPolicy::ACCUMULATOR_SOURCE_OVER &&
          ((later.item.color >> 24) & 0xff) == 0;
      if (later.ordinal == candidate.selection.itemOrdinal || transparentSourceOver ||
          !DrawCovers(later.item, px, py))
        continue;
      CLog::Log(LOGINFO,
                "VULKAN-GUI-PIXEL-PROBE phase=OVERWRITE selectedOrdinal={} x={} y={} "
                "overlapOrdinal={} relativeOrder={} windowId={} controlId={} "
                "blendPolicy={} alpha={} result=OVERLAP",
                candidate.selection.itemOrdinal, candidate.selection.x, candidate.selection.y,
                later.ordinal,
                later.ordinal < candidate.selection.itemOrdinal ? "earlier" : "later",
                later.item.diagnosticWindowId, later.item.diagnosticControlId,
                BlendPolicyName(later.item.blendPolicy),
                static_cast<unsigned int>((later.item.color >> 24) & 0xff));
      coveredByOtherItem = true;
      break;
    }
    if (coveredByOtherItem)
      continue;
    m_pixelProbeSelection = candidate.selection;
    m_pixelProbeSelection->targetGeneration = m_transaction.targetGeneration;
    CLog::Log(
        LOGINFO,
        "VULKAN-GUI-PIXEL-PROBE phase=SELECT frameSequence={} targetFrameGeneration={} "
        "itemOrdinal={} windowId={} controlId={} sourceInstance={} sourceGeneration={} "
        "snapshotIdentity={} inside=({}, {}) sourceTexel=({}, {}) sourceRGBA=({}, {}, {}, {}) "
        "sourceRGBA01=({}, {}, {}, {}) sourcePitch={} sourceRegion3x3Nonzero={} "
        "sampling={} otherItemOverlap=false",
        candidate.selection.frameSequence, candidate.selection.targetFrameGeneration,
        candidate.selection.itemOrdinal, candidate.selection.windowId,
        candidate.selection.controlId, candidate.selection.source.instance.value,
        candidate.selection.source.generation.value, candidate.selection.snapshotIdentity,
        candidate.selection.x, candidate.selection.y, candidate.selection.sourceSampleX,
        candidate.selection.sourceSampleY, candidate.selection.sourceRgba[0],
        candidate.selection.sourceRgba[1], candidate.selection.sourceRgba[2],
        candidate.selection.sourceRgba[3], candidate.selection.sourceRgba[0] / 255.0F,
        candidate.selection.sourceRgba[1] / 255.0F, candidate.selection.sourceRgba[2] / 255.0F,
        candidate.selection.sourceRgba[3] / 255.0F, candidate.selection.sourcePitch,
        candidate.selection.sourceRegionNonzero, static_cast<int>(candidate.selection.sampling));
    return;
  }
}

VulkanGuiFrameStatus VulkanGuiConsumer::EndFrame(VulkanGuiTargetPool& pool) noexcept
{
  const auto status = EndFrame();
  if (status == VulkanGuiFrameStatus::NO_WORK)
  {
    const auto poolStatus = pool.CancelGuiFrame(m_frame, !m_materializationComplete);
    return poolStatus == VulkanGuiTargetPoolStatus::ACQUIRED ? status
                                                             : VulkanGuiFrameStatus::INVALID_STATE;
  }
  if (status != VulkanGuiFrameStatus::SUCCESS)
    return status;
  if (pool.MarkGuiPending(m_transaction) != VulkanGuiTargetPoolStatus::ACQUIRED)
    return VulkanGuiFrameStatus::INVALID_STATE;
  return status;
}

VulkanGuiFrameStatus VulkanGuiConsumer::CancelFrame() noexcept
{
  if (m_frameEnded)
    return VulkanGuiFrameStatus::INVALID_STATE;
  if (!m_frame.CancelFrame())
    return VulkanGuiFrameStatus::INVALID_STATE;
  m_transaction = {};
  m_frameEnded = true;
  return VulkanGuiFrameStatus::SUCCESS;
}

VulkanGuiFrameStatus VulkanGuiConsumer::CancelFrame(VulkanGuiTargetPool& pool) noexcept
{
  if (m_frameEnded)
    return VulkanGuiFrameStatus::INVALID_STATE;
  if (!m_frame.CancelFrame())
    return VulkanGuiFrameStatus::INVALID_STATE;
  const auto status = pool.CancelGuiFrame(m_frame);
  if (status != VulkanGuiTargetPoolStatus::ACQUIRED)
    return VulkanGuiFrameStatus::INVALID_STATE;
  m_transaction = {};
  m_frameEnded = true;
  return VulkanGuiFrameStatus::SUCCESS;
}

VulkanGuiConsumerStatus VulkanGuiConsumer::Poll() noexcept
{
  const auto resolverStatus = m_association.Poll();
  if (m_frame.State() == VulkanGuiFrameExecutorState::FRAME_PENDING)
  {
    const auto status = m_frame.Poll(m_transaction);
    if (status == VulkanGuiOffscreenPollStatus::PENDING)
      return VulkanGuiConsumerStatus::PENDING;
    if (status == VulkanGuiOffscreenPollStatus::COMPLETE)
      return m_materializationComplete ? VulkanGuiConsumerStatus::RECORDED
                                       : VulkanGuiConsumerStatus::INCOMPLETE;
    return status == VulkanGuiOffscreenPollStatus::CONTAINED ? VulkanGuiConsumerStatus::CONTAINED
                                                             : VulkanGuiConsumerStatus::FAILED;
  }
  if (m_frameEnded && !m_materializationComplete)
    return VulkanGuiConsumerStatus::INCOMPLETE;
  if (resolverStatus == VulkanGuiTextureResolverPollStatus::PENDING)
    return VulkanGuiConsumerStatus::PENDING;
  if (resolverStatus == VulkanGuiTextureResolverPollStatus::CONTAINED)
    return VulkanGuiConsumerStatus::CONTAINED;
  if (resolverStatus == VulkanGuiTextureResolverPollStatus::FAILED)
    return VulkanGuiConsumerStatus::FAILED;
  return VulkanGuiConsumerStatus::RECORDED;
}

VulkanGuiConsumerStatus VulkanGuiConsumer::Poll(
    VulkanGuiTargetPool& pool, std::optional<VulkanGuiCompletedTargetLease>& lease) noexcept
{
  const auto status = Poll();
  if (m_frame.State() != VulkanGuiFrameExecutorState::COMPLETED)
    return status;
  const auto poolStatus =
      pool.CompleteGuiFrame(m_frame, m_transaction, m_materializationComplete, lease,
                            m_pixelProbeSelection ? &*m_pixelProbeSelection : nullptr);
  if (poolStatus == VulkanGuiTargetPoolStatus::ACQUIRED ||
      poolStatus == VulkanGuiTargetPoolStatus::CONTAINED)
    m_pixelProbeSelection.reset();
  if (poolStatus == VulkanGuiTargetPoolStatus::PIXEL_PROBE_PENDING)
    return VulkanGuiConsumerStatus::PENDING;
  if (poolStatus == VulkanGuiTargetPoolStatus::CONTENT_INCOMPLETE)
    return VulkanGuiConsumerStatus::INCOMPLETE;
  if (poolStatus != VulkanGuiTargetPoolStatus::ACQUIRED)
    return VulkanGuiConsumerStatus::CONTAINED;
  return status;
}

std::optional<VulkanCompletedDrawTarget> VulkanGuiConsumer::TakeCompletedTarget() noexcept
{
  if (!m_materializationComplete)
  {
    // Consume and retire the completed GPU target without exposing it as
    // authoritative GUI content.
    static_cast<void>(m_frame.TakeCompletedTarget());
    return std::nullopt;
  }
  return m_frame.TakeCompletedTarget();
}
} // namespace KODI::RENDERING::VULKAN
