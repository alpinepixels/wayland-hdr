#include "VulkanGuiConsumer.h"

#include "VulkanGuiTargetPool.h"
#include "guilib/Texture.h"
#include "utils/FlightRecorder.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"

#include <algorithm>
#include <cmath>
#include <cstring>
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

uint16_t GuiConsumerReturnSite(const char* reason) noexcept
{
  if (std::strcmp(reason, "executor_not_recording") == 0) return 1;
  if (std::strcmp(reason, "diffuse_texture_unsupported") == 0) return 2;
  if (std::strcmp(reason, "hdr_source_over_unsupported") == 0) return 3;
  if (std::strcmp(reason, "non_finite_vertex") == 0) return 4;
  if (std::strcmp(reason, "zero_alpha_source_over_noop") == 0) return 5;
  if (std::strcmp(reason, "texture_pointer_absent") == 0) return 6;
  if (std::strcmp(reason, "source_color_domain_unqualified") == 0) return 7;
  if (std::strcmp(reason, "resolver_invalid_source") == 0) return 8;
  if (std::strcmp(reason, "resolver_pending") == 0) return 9;
  if (std::strcmp(reason, "resolver_unsupported") == 0) return 10;
  if (std::strcmp(reason, "resolver_contained") == 0) return 11;
  if (std::strcmp(reason, "resolver_failed_pre_issue") == 0) return 12;
  if (std::strcmp(reason, "resolved_lease_invalid") == 0) return 13;
  if (std::strcmp(reason, "texture_snapshot_color_domain_mismatch") == 0) return 14;
  if (std::strcmp(reason, "geometry_arena_capacity_exhausted") == 0) return 15;
  if (std::strcmp(reason, "record_draw_failed") == 0) return 16;
  if (std::strcmp(reason, "resolver_status") == 0) return 17;
  if (std::strcmp(reason, "diffuse_resolver_status") == 0) return 18;
  if (std::strcmp(reason, "diffuse_resolved_lease_invalid") == 0) return 19;
  return 0;
}

void RecordGuiConsumerReturn(uint16_t site, VulkanGuiConsumerStatus status,
                             VulkanGuiFrameExecutorState stateBefore,
                             VulkanGuiFrameExecutorState stateAfter,
                             uint64_t frameGeneration,
                             const VulkanGuiFrameTransaction& transaction,
                             GUITextureSourceIdentity source, uint64_t snapshotIdentity,
                             uint64_t itemOrdinal, int resolverStatus) noexcept
{
  if (!KODI::UTILS::FlightRecorderIsEnabled())
    return;
  // Successful per-item recording is ordinary draw-loop traffic. Consumer failures,
  // pending work, and contained items remain observable.
  if (status == VulkanGuiConsumerStatus::RECORDED)
    return;
  const bool pending = status == VulkanGuiConsumerStatus::PENDING;
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::GUI_OUTPUT_LIFECYCLE,
      KODI::UTILS::FlightEvent::STATE,
      static_cast<uint16_t>((pending ? 1 :
                            (status == VulkanGuiConsumerStatus::RECORDED ||
                             (site == 5 && status == VulkanGuiConsumerStatus::CONTAINED))
                                ? 2 : 1) | (site == 9 ? 8 : 0)), 345,
      {KODI::UTILS::CurrentFlightDiagnosticOpportunityIdentity(), site,
       static_cast<uint64_t>(status), static_cast<uint64_t>(stateBefore),
       static_cast<uint64_t>(stateAfter), frameGeneration, transaction.targetGeneration,
       transaction.completionToken.timelineValue, source.instance.value,
       source.generation.value, snapshotIdentity,
       (itemOrdinal << 16) | (static_cast<uint64_t>(static_cast<uint32_t>(resolverStatus)) & 0xffff)});
}

void RecordGuiConsumerFrameReturn(uint16_t site, uint64_t status,
                                 VulkanGuiFrameExecutorState stateBefore,
                                 VulkanGuiFrameExecutorState stateAfter, uint64_t targetGeneration,
                                 uint64_t sequence, uint64_t completionToken,
                                 uint64_t predicate, uint64_t expected, uint64_t observed,
                                 uint64_t nextEdge, uint16_t availability, bool asynchronous) noexcept
{
  if (!KODI::UTILS::FlightRecorderIsEnabled())
    return;
  if (availability == 0 && !asynchronous && status != 0)
    availability = 1; // Failed predicate requires corrected input or a new owner operation.
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::GUI_OUTPUT_LIFECYCLE,
      KODI::UTILS::FlightEvent::STATE,
      static_cast<uint16_t>(availability | (asynchronous ? 4 : 0) |
                            (asynchronous && (site == 400 || site == 404 || site == 501) ? 8 : 0)), 346,
      {KODI::UTILS::CurrentFlightDiagnosticOpportunityIdentity(), site, status,
       static_cast<uint64_t>(stateBefore), static_cast<uint64_t>(stateAfter),
       targetGeneration, sequence, completionToken, predicate, expected, observed,
       nextEdge});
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
  const auto before = m_frame.State();
  const auto acquire = pool.AcquireForGui(m_frame);
  if (acquire != VulkanGuiTargetPoolStatus::ACQUIRED)
  {
    RecordGuiConsumerFrameReturn(100, static_cast<uint64_t>(VulkanGuiFrameStatus::TARGET_NOT_READY),
                                 before, m_frame.State(), m_frame.TargetGeneration(),
                                 m_diagnosticFrameSequence, 0, 100,
                                 static_cast<uint64_t>(VulkanGuiTargetPoolStatus::ACQUIRED),
                                 static_cast<uint64_t>(acquire), 1, 0, false);
    return VulkanGuiFrameStatus::TARGET_NOT_READY;
  }
  const auto result = BeginFrame(true);
  RecordGuiConsumerFrameReturn(101, static_cast<uint64_t>(result), before, m_frame.State(),
                               m_frame.TargetGeneration(), m_diagnosticFrameSequence,
                               m_transaction.completionToken.timelineValue, 101,
                               static_cast<uint64_t>(VulkanGuiFrameStatus::SUCCESS),
                               static_cast<uint64_t>(result), 2,
                               result == VulkanGuiFrameStatus::SUCCESS ? 2 : 0, false);
  return result;
}

VulkanGuiFrameStatus VulkanGuiConsumer::BeginFrame(bool initialMaterialization) noexcept
{
  const auto stateBefore = m_frame.State();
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
  // Capture the entire overlap history or none of it for this frame.
  m_capturePixelProbe = VulkanGuiPixelProbeEnabled();
  if (m_diagnosticFrameSequence != std::numeric_limits<std::uint64_t>::max())
    ++m_diagnosticFrameSequence;
  const auto result = initialMaterialization ? m_frame.BeginInitialMaterializationFrame()
                                             : m_frame.BeginFrame();
  RecordGuiConsumerFrameReturn(102, static_cast<uint64_t>(result), stateBefore, m_frame.State(),
                               m_frame.TargetGeneration(), m_diagnosticFrameSequence,
                               m_transaction.completionToken.timelineValue, 102,
                               static_cast<uint64_t>(VulkanGuiFrameStatus::SUCCESS),
                               static_cast<uint64_t>(result), 2,
                               result == VulkanGuiFrameStatus::SUCCESS ? 2 : 0, false);
  return result;
}

VulkanGuiFrameStatus VulkanGuiConsumer::BeginFrame(VulkanGuiTargetPool& pool) noexcept
{
  const auto before = m_frame.State();
  const auto acquire = pool.AcquireForGui(m_frame);
  if (acquire != VulkanGuiTargetPoolStatus::ACQUIRED)
  {
    RecordGuiConsumerFrameReturn(103, static_cast<uint64_t>(VulkanGuiFrameStatus::TARGET_NOT_READY),
                                 before, m_frame.State(), m_frame.TargetGeneration(),
                                 m_diagnosticFrameSequence, 0, 103,
                                 static_cast<uint64_t>(VulkanGuiTargetPoolStatus::ACQUIRED),
                                 static_cast<uint64_t>(acquire), 1, 0, false);
    return VulkanGuiFrameStatus::TARGET_NOT_READY;
  }
  const auto result = BeginFrame();
  RecordGuiConsumerFrameReturn(104, static_cast<uint64_t>(result), before, m_frame.State(),
                               m_frame.TargetGeneration(), m_diagnosticFrameSequence,
                               m_transaction.completionToken.timelineValue, 104,
                               static_cast<uint64_t>(VulkanGuiFrameStatus::SUCCESS),
                               static_cast<uint64_t>(result), 2,
                               result == VulkanGuiFrameStatus::SUCCESS ? 2 : 0, false);
  return result;
}

VulkanGuiConsumerStatus VulkanGuiConsumer::ResolveStatus(
    VulkanGuiTextureResolveStatus status) const noexcept
{
  switch (status)
  {
    case VulkanGuiTextureResolveStatus::PENDING:
      return VulkanGuiConsumerStatus::PENDING;
    case VulkanGuiTextureResolveStatus::INVALID_SOURCE:
    case VulkanGuiTextureResolveStatus::PIXELS_REQUIRED:
      return VulkanGuiConsumerStatus::SOURCE_UNAVAILABLE;
    case VulkanGuiTextureResolveStatus::UNSUPPORTED:
      return VulkanGuiConsumerStatus::UNSUPPORTED;
    case VulkanGuiTextureResolveStatus::CONTAINED:
      return VulkanGuiConsumerStatus::CONTAINED;
    case VulkanGuiTextureResolveStatus::READY:
      return VulkanGuiConsumerStatus::RECORDED;
    case VulkanGuiTextureResolveStatus::PENDING_DEPENDENCY:
      return VulkanGuiConsumerStatus::RECORDED;
    case VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE:
      return VulkanGuiConsumerStatus::FAILED;
  }
  return VulkanGuiConsumerStatus::FAILED;
}

VulkanGuiConsumerStatus VulkanGuiConsumer::ConsumeDrawItem(const GUITextureDrawItem& item) noexcept
{
  const auto stateBefore = m_frame.State();
  ++m_drawItemCount;
  m_quadCount += item.quads.size();
  const auto itemOrdinal = m_drawItemCount;
  if (item.quads.empty())
    ++m_emptyNoOpCount;
  auto finish = [this, &item, itemOrdinal, stateBefore](VulkanGuiConsumerStatus status,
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
      const auto* pixels = texture ? texture->GetPixelsReadOnly() : nullptr;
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
      KODI_VIDEO_DIAGNOSTIC_LOG(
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
    if (KODI::UTILS::FlightRecorderIsEnabled())
    {
      const auto* texture = item.texture;
      const auto source = texture ? texture->SourceIdentity() : GUITextureSourceIdentity{};
      const auto snapshotIdentity = texture ? m_association.SnapshotIdentity(source) : 0;
      RecordGuiConsumerReturn(GuiConsumerReturnSite(reason), status, stateBefore,
                              m_frame.State(), m_frame.FrameGeneration(), m_transaction,
                              source, snapshotIdentity, itemOrdinal, resolverStatus);
    }
    return status;
  };
  if (m_frame.State() != VulkanGuiFrameExecutorState::RECORDING)
    return finish(VulkanGuiConsumerStatus::FAILED, "executor_not_recording");
  // An item with no geometry is explicitly a legitimate no-op. A non-empty
  // item without a source texture is not materialized and must invalidate this
  // frame even though no draw command can be recorded for it.
  if (item.quads.empty())
    return finish(VulkanGuiConsumerStatus::RECORDED);
  // Diffuse (mask) textures are drawn by the pipeline set's diffuse variants.
  // A set built without them (injected test pipelines) still rejects the item
  // so the frame is marked incomplete rather than drawn without its mask.
  if (item.diffuse && !m_frame.SupportsDiffuse())
    return finish(VulkanGuiConsumerStatus::UNSUPPORTED, "diffuse_texture_unsupported");
  for (const auto& quad : item.quads)
  {
    for (const auto& vertex : quad.vertices)
    {
      if (!std::isfinite(vertex.x) || !std::isfinite(vertex.y) || !std::isfinite(vertex.z) ||
          !std::isfinite(vertex.u) || !std::isfinite(vertex.v) ||
          (item.diffuse && (!std::isfinite(vertex.diffuseU) || !std::isfinite(vertex.diffuseV))))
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

  const auto resolved = m_association.ResolveForDraw(*item.texture);
  if (resolved.status != VulkanGuiTextureResolveStatus::READY &&
      resolved.status != VulkanGuiTextureResolveStatus::PENDING_DEPENDENCY)
  {
    const auto status = ResolveStatus(resolved.status);
    const char* reason = "resolver_status";
    if (resolved.status == VulkanGuiTextureResolveStatus::INVALID_SOURCE)
      reason = "resolver_invalid_source";
    else if (resolved.status == VulkanGuiTextureResolveStatus::PENDING)
      reason = "resolver_pending";
    else if (resolved.status == VulkanGuiTextureResolveStatus::PIXELS_REQUIRED)
      reason = "resolver_pixels_required";
    else if (resolved.status == VulkanGuiTextureResolveStatus::UNSUPPORTED)
      reason = "resolver_unsupported";
    else if (resolved.status == VulkanGuiTextureResolveStatus::CONTAINED)
      reason = "resolver_contained";
    else if (resolved.status == VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE)
      reason = "resolver_failed_pre_issue";
    return finish(status, reason, static_cast<int>(resolved.status));
  }
  const bool pendingDependency =
      resolved.status == VulkanGuiTextureResolveStatus::PENDING_DEPENDENCY;
  if ((pendingDependency && !resolved.dependencyLease.IsValid()) ||
      (!pendingDependency && !resolved.lease.IsValid()))
    return finish(VulkanGuiConsumerStatus::FAILED, "resolved_lease_invalid",
                  static_cast<int>(resolved.status));
  const auto snapshot = m_association.Snapshot(item.texture->SourceIdentity());
  if (!snapshot || snapshot->SourceColorDomain() != item.sourceColorDomain)
    return finish(VulkanGuiConsumerStatus::UNSUPPORTED, "texture_snapshot_color_domain_mismatch");

  // The diffuse texture is resolved through the same live association as the
  // primary: it becomes READY or a pending upload dependency of this frame, and
  // any other outcome leaves the frame incomplete exactly as a primary would.
  VulkanGuiTextureResolveResult diffuseResolved;
  bool diffusePendingDependency = false;
  if (item.diffuse)
  {
    diffuseResolved = m_association.ResolveForDraw(*item.diffuse);
    if (diffuseResolved.status != VulkanGuiTextureResolveStatus::READY &&
        diffuseResolved.status != VulkanGuiTextureResolveStatus::PENDING_DEPENDENCY)
      return finish(ResolveStatus(diffuseResolved.status), "diffuse_resolver_status",
                    static_cast<int>(diffuseResolved.status));
    diffusePendingDependency =
        diffuseResolved.status == VulkanGuiTextureResolveStatus::PENDING_DEPENDENCY;
    if ((diffusePendingDependency && !diffuseResolved.dependencyLease.IsValid()) ||
        (!diffusePendingDependency && !diffuseResolved.lease.IsValid()))
      return finish(VulkanGuiConsumerStatus::FAILED, "diffuse_resolved_lease_invalid",
                    static_cast<int>(diffuseResolved.status));
  }

  VulkanGuiDrawRequest request;
  request.color = item.color;
  request.sourceColorDomain = item.sourceColorDomain;
  request.depth = item.depth;
  request.hasClip = item.hasClip;
  request.clip = item.clip;
  request.blendPolicy = item.blendPolicy;
  request.hasDiffuse = item.diffuse != nullptr;
  const auto recordWith = [&](const auto& primaryLease) {
    if (!request.hasDiffuse)
      return m_frame.RecordDraw(request, primaryLease.Clone());
    return diffusePendingDependency
               ? m_frame.RecordDraw(request, primaryLease.Clone(),
                                    diffuseResolved.dependencyLease.Clone())
               : m_frame.RecordDraw(request, primaryLease.Clone(), diffuseResolved.lease.Clone());
  };
  const auto record = [&]() {
    return pendingDependency ? recordWith(resolved.dependencyLease) : recordWith(resolved.lease);
  };
  const auto failure = [&](VulkanGuiFrameStatus status) {
    return finish(VulkanGuiConsumerStatus::FAILED,
                  status == VulkanGuiFrameStatus::GEOMETRY_CAPACITY_EXHAUSTED
                      ? "geometry_arena_capacity_exhausted"
                      : "record_draw_failed",
                  static_cast<int>(status));
  };
  if (item.diagnosticPrimitive == GUITextureDrawDiagnosticPrimitive::FONT_GLYPHS &&
      !request.hasDiffuse && item.quads.size() > 1)
  {
    // A producer font item already shares texture, colour, depth, clip and blend policy.
    // Keep its triangle order, never combine separate items, and bound the scratch storage.
    std::array<VulkanGuiVertex, 4 * MAX_GUI_GLYPH_BATCH_QUADS> vertices;
    for (std::size_t offset = 0; offset < item.quads.size();)
    {
      const auto count = std::min(MAX_GUI_GLYPH_BATCH_QUADS, item.quads.size() - offset);
      for (std::size_t q = 0; q < count; ++q)
      {
        const auto& quad = item.quads[offset + q];
        for (std::size_t i = 0; i < quad.vertices.size(); ++i)
        {
          const auto& vertex = quad.vertices[i];
          vertices[q * 4 + i] = {vertex.x, vertex.y, vertex.u, vertex.v,
                                 vertex.diffuseU, vertex.diffuseV};
        }
      }
      request.batchVertices = std::span<const VulkanGuiVertex>{vertices.data(), count * 4};
      const auto status = record();
      if (status != VulkanGuiFrameStatus::SUCCESS && status != VulkanGuiFrameStatus::NO_WORK)
        return failure(status);
      offset += count;
    }
    request.batchVertices = {};
  }
  else
  {
    for (const auto& quad : item.quads)
    {
      for (size_t i = 0; i < request.vertices.size(); ++i)
      {
        request.vertices[i] = {quad.vertices[i].x,        quad.vertices[i].y,
                               quad.vertices[i].u,        quad.vertices[i].v,
                               quad.vertices[i].diffuseU, quad.vertices[i].diffuseV};
      }
      const auto status = record();
      // A clip covering no target pixel legitimately draws nothing.
      if (status != VulkanGuiFrameStatus::SUCCESS && status != VulkanGuiFrameStatus::NO_WORK)
        return failure(status);
    }
  }
  const auto recorded = finish(VulkanGuiConsumerStatus::RECORDED);
  if (recorded == VulkanGuiConsumerStatus::RECORDED && m_capturePixelProbe)
  {
    try
    {
      m_recordedItems.push_back({itemOrdinal, item});
    }
    catch (...)
    {
      // Diagnostics must never alter successful draw recording.
    }
    if (item.diagnosticWindowId == 12901)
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
          if (snapshot->Format() == VK_FORMAT_B8G8R8A8_UNORM)
            std::swap(sourceRgba[0], sourceRgba[2]);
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
            "bindingState={} guiResourceGeneration={} uploadGeneration={} "
            "textureImageGeneration={} scaling={} mipmapped={} "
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
            static_cast<int>(item.texture->GetSwizzle()),
            pendingDependency ? "PENDING_DEPENDENCY" : "READY",
            pendingDependency ? 0 : resolved.lease.GuiResourceGeneration(),
            pendingDependency ? resolved.dependencyLease.UploadGeneration() : 0,
            pendingDependency ? resolved.dependencyLease.ImageGeneration()
                              : resolved.lease.ImageGeneration(),
            static_cast<int>(item.texture->GetScalingMethod()),
            item.texture->IsMipmapped(), quad.vertices[0].x, quad.vertices[0].y, quad.vertices[0].u,
            quad.vertices[0].v, quad.vertices[1].x, quad.vertices[1].y, quad.vertices[1].u,
            quad.vertices[1].v, quad.vertices[2].x, quad.vertices[2].y, quad.vertices[2].u,
            quad.vertices[2].v, quad.vertices[3].x, quad.vertices[3].y, quad.vertices[3].u,
            quad.vertices[3].v, minX, minY, maxX, maxY, item.hasClip,
            HandleValue(pendingDependency ? resolved.dependencyLease.DescriptorSet()
                                          : resolved.lease.DescriptorSet()),
            HandleValue(pendingDependency ? resolved.dependencyLease.ImageView()
                                          : resolved.lease.ImageView()),
            static_cast<int>(pendingDependency ? resolved.dependencyLease.ImageLayout()
                                               : resolved.lease.ImageLayout()),
            static_cast<int>(pendingDependency ? resolved.dependencyLease.SamplingPolicy()
                                               : resolved.lease.SamplingPolicy()));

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
            m_pixelProbeCandidates.push_back({selection});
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
  const auto stateBefore = m_frame.State();
  if (m_frameEnded)
  {
    RecordGuiConsumerFrameReturn(200, static_cast<uint64_t>(VulkanGuiFrameStatus::INVALID_STATE),
                                 stateBefore, m_frame.State(), m_transaction.targetGeneration,
                                 m_diagnosticFrameSequence,
                                 m_transaction.completionToken.timelineValue, 200, 0, 1,
                                 3, 0, false);
    return VulkanGuiFrameStatus::INVALID_STATE;
  }
  const auto status = m_frame.EndFrame(m_transaction);
  SelectPixelProbeCandidate();
  if (status == VulkanGuiFrameStatus::SUCCESS || status == VulkanGuiFrameStatus::NO_WORK)
    m_frameEnded = true;
  if (m_drawItemCount != 0 || !m_materializationComplete)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-GUI-OSD phase=CONSUMER_FRAME status={} executorState={} targetGeneration={} "
        "sequence={} completionToken={} drawItems={} quads={} recordedItems={} "
        "emptyNoOps={} statusRecorded={} statusIncomplete={} statusPending={} "
        "statusUnsupported={} statusSourceUnavailable={} statusFailed={} statusContained={} "
        "materializationComplete={} initialLayout={}",
        static_cast<int>(status), static_cast<int>(m_frame.State()), m_transaction.targetGeneration,
        m_transaction.sequence, m_transaction.completionToken.timelineValue, m_drawItemCount,
        m_quadCount, m_recordedItemCount, m_emptyNoOpCount, m_statusCounts[0], m_statusCounts[1],
        m_statusCounts[2], m_statusCounts[3], m_statusCounts[4], m_statusCounts[5],
        m_statusCounts[6], m_materializationComplete,
        static_cast<int>(m_transaction.initialLayout));
  }
  RecordGuiConsumerFrameReturn(201, static_cast<uint64_t>(status), stateBefore, m_frame.State(),
                               m_transaction.targetGeneration, m_diagnosticFrameSequence,
                               m_transaction.completionToken.timelineValue, 201,
                               static_cast<uint64_t>(VulkanGuiFrameStatus::SUCCESS),
                               static_cast<uint64_t>(status), 4,
                               status == VulkanGuiFrameStatus::SUCCESS ? 1 : 0,
                               status == VulkanGuiFrameStatus::SUCCESS);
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
  const auto stateBefore = m_frame.State();
  const auto status = EndFrame();
  if (status == VulkanGuiFrameStatus::NO_WORK)
  {
    const auto poolStatus = pool.CancelGuiFrame(m_frame, !m_materializationComplete);
    const auto result = poolStatus == VulkanGuiTargetPoolStatus::ACQUIRED ? status
                                                                         : VulkanGuiFrameStatus::INVALID_STATE;
    RecordGuiConsumerFrameReturn(202, static_cast<uint64_t>(result), m_frame.State(),
                                 m_frame.State(), m_transaction.targetGeneration,
                                 m_diagnosticFrameSequence, 0, 202,
                                 static_cast<uint64_t>(VulkanGuiTargetPoolStatus::ACQUIRED),
                                 static_cast<uint64_t>(poolStatus), 5,
                                 poolStatus == VulkanGuiTargetPoolStatus::ACQUIRED ? 2 : 0,
                                 false);
    return result;
  }
  if (status != VulkanGuiFrameStatus::SUCCESS)
  {
    // A revoked pending-upload dependency can reject the frame before queue
    // submission. Return its exact unsubmitted target to the pool instead of
    // leaving the slot GUI_OWNED and exhausting future GUI admissions.
    const auto targetGeneration = m_transaction.targetGeneration;
    const auto poolStatus = pool.CancelGuiFrame(m_frame, true);
    const auto stateAfter = m_frame.State();
    const auto result = poolStatus == VulkanGuiTargetPoolStatus::ACQUIRED ||
                                poolStatus == VulkanGuiTargetPoolStatus::CONTAINED
                            ? status
                            : VulkanGuiFrameStatus::INVALID_STATE;
    m_transaction = {};
    m_frameEnded = true;
    RecordGuiConsumerFrameReturn(203, static_cast<uint64_t>(result), stateBefore,
                                 stateAfter, targetGeneration,
                                 m_diagnosticFrameSequence, 0, 203,
                                 static_cast<uint64_t>(VulkanGuiFrameStatus::SUCCESS),
                                 static_cast<uint64_t>(poolStatus), 4, 0, false);
    return result;
  }
  const auto poolStatus = pool.MarkGuiPending(m_transaction);
  if (poolStatus != VulkanGuiTargetPoolStatus::ACQUIRED)
  {
    RecordGuiConsumerFrameReturn(204, static_cast<uint64_t>(VulkanGuiFrameStatus::INVALID_STATE),
                                 m_frame.State(), m_frame.State(), m_transaction.targetGeneration,
                                 m_diagnosticFrameSequence,
                                 m_transaction.completionToken.timelineValue, 204,
                                 static_cast<uint64_t>(VulkanGuiTargetPoolStatus::ACQUIRED),
                                 static_cast<uint64_t>(poolStatus), 6, 0, false);
    return VulkanGuiFrameStatus::INVALID_STATE;
  }
  RecordGuiConsumerFrameReturn(205, static_cast<uint64_t>(status), m_frame.State(),
                               m_frame.State(), m_transaction.targetGeneration,
                               m_diagnosticFrameSequence,
                               m_transaction.completionToken.timelineValue, 205,
                               static_cast<uint64_t>(VulkanGuiTargetPoolStatus::ACQUIRED),
                               static_cast<uint64_t>(poolStatus), 7, 1, true);
  return status;
}

VulkanGuiFrameStatus VulkanGuiConsumer::CancelFrame() noexcept
{
  const auto before = m_frame.State();
  const auto transaction = m_transaction;
  if (m_frameEnded)
  {
    RecordGuiConsumerFrameReturn(300, static_cast<uint64_t>(VulkanGuiFrameStatus::INVALID_STATE),
                                 before, m_frame.State(), m_transaction.targetGeneration,
                                 m_diagnosticFrameSequence, 0, 300, 0, 1, 3, 0, false);
    return VulkanGuiFrameStatus::INVALID_STATE;
  }
  if (!m_frame.CancelFrame())
  {
    RecordGuiConsumerFrameReturn(301, static_cast<uint64_t>(VulkanGuiFrameStatus::INVALID_STATE),
                                 before, m_frame.State(), m_transaction.targetGeneration,
                                 m_diagnosticFrameSequence, 0, 301, 1, 0, 3, 0, false);
    return VulkanGuiFrameStatus::INVALID_STATE;
  }
  m_transaction = {};
  m_frameEnded = true;
  RecordGuiConsumerFrameReturn(302, static_cast<uint64_t>(VulkanGuiFrameStatus::SUCCESS), before,
                               m_frame.State(), transaction.targetGeneration,
                               m_diagnosticFrameSequence, transaction.completionToken.timelineValue,
                               302, 1, 1, 4, 2, false);
  return VulkanGuiFrameStatus::SUCCESS;
}

VulkanGuiFrameStatus VulkanGuiConsumer::CancelFrame(VulkanGuiTargetPool& pool) noexcept
{
  const auto before = m_frame.State();
  const auto transaction = m_transaction;
  if (m_frameEnded)
  {
    RecordGuiConsumerFrameReturn(303, static_cast<uint64_t>(VulkanGuiFrameStatus::INVALID_STATE),
                                 before, m_frame.State(), m_transaction.targetGeneration,
                                 m_diagnosticFrameSequence, 0, 303, 0, 1, 3, 0, false);
    return VulkanGuiFrameStatus::INVALID_STATE;
  }
  if (!m_frame.CancelFrame())
  {
    RecordGuiConsumerFrameReturn(304, static_cast<uint64_t>(VulkanGuiFrameStatus::INVALID_STATE),
                                 before, m_frame.State(), m_transaction.targetGeneration,
                                 m_diagnosticFrameSequence, 0, 304, 1, 0, 3, 0, false);
    return VulkanGuiFrameStatus::INVALID_STATE;
  }
  const auto status = pool.CancelGuiFrame(m_frame);
  if (status != VulkanGuiTargetPoolStatus::ACQUIRED)
  {
    RecordGuiConsumerFrameReturn(305, static_cast<uint64_t>(VulkanGuiFrameStatus::INVALID_STATE),
                                 before, m_frame.State(), m_transaction.targetGeneration,
                                 m_diagnosticFrameSequence, 0, 305,
                                 static_cast<uint64_t>(VulkanGuiTargetPoolStatus::ACQUIRED),
                                 static_cast<uint64_t>(status), 5, 0, false);
    return VulkanGuiFrameStatus::INVALID_STATE;
  }
  m_transaction = {};
  m_frameEnded = true;
  RecordGuiConsumerFrameReturn(306, static_cast<uint64_t>(VulkanGuiFrameStatus::SUCCESS), before,
                               m_frame.State(), transaction.targetGeneration,
                               m_diagnosticFrameSequence, transaction.completionToken.timelineValue, 306,
                               static_cast<uint64_t>(VulkanGuiTargetPoolStatus::ACQUIRED),
                               static_cast<uint64_t>(status), 6, 2, false);
  return VulkanGuiFrameStatus::SUCCESS;
}

VulkanGuiConsumerStatus VulkanGuiConsumer::Poll() noexcept
{
  const auto stateBefore = m_frame.State();
  const auto resolverStatus = m_association.Poll();
  if (m_frame.State() == VulkanGuiFrameExecutorState::FRAME_PENDING)
  {
    const auto status = m_frame.Poll(m_transaction);
    if (status == VulkanGuiOffscreenPollStatus::PENDING)
    {
      RecordGuiConsumerFrameReturn(400, static_cast<uint64_t>(VulkanGuiConsumerStatus::PENDING),
                                   stateBefore, m_frame.State(), m_transaction.targetGeneration,
                                   m_transaction.sequence,
                                   m_transaction.completionToken.timelineValue, 400,
                                   static_cast<uint64_t>(VulkanGuiOffscreenPollStatus::COMPLETE),
                                   static_cast<uint64_t>(status), 1, 1, true);
      return VulkanGuiConsumerStatus::PENDING;
    }
    if (status == VulkanGuiOffscreenPollStatus::COMPLETE)
    {
      const auto result = m_materializationComplete ? VulkanGuiConsumerStatus::RECORDED
                                                    : VulkanGuiConsumerStatus::INCOMPLETE;
      RecordGuiConsumerFrameReturn(401, static_cast<uint64_t>(result), stateBefore,
                                   m_frame.State(), m_transaction.targetGeneration,
                                   m_transaction.sequence,
                                   m_transaction.completionToken.timelineValue, 401,
                                   static_cast<uint64_t>(VulkanGuiOffscreenPollStatus::COMPLETE),
                                   static_cast<uint64_t>(status), 2, 2, false);
      return result;
    }
    const auto result = status == VulkanGuiOffscreenPollStatus::CONTAINED
                            ? VulkanGuiConsumerStatus::CONTAINED
                            : VulkanGuiConsumerStatus::FAILED;
    RecordGuiConsumerFrameReturn(402, static_cast<uint64_t>(result), stateBefore,
                                 m_frame.State(), m_transaction.targetGeneration,
                                 m_transaction.sequence,
                                 m_transaction.completionToken.timelineValue, 402,
                                 static_cast<uint64_t>(VulkanGuiOffscreenPollStatus::COMPLETE),
                                 static_cast<uint64_t>(status), 3, 0, false);
    return result;
  }
  if (m_frame.State() == VulkanGuiFrameExecutorState::CONTAINED)
    return VulkanGuiConsumerStatus::CONTAINED;
  if (m_frameEnded && !m_materializationComplete)
  {
    RecordGuiConsumerFrameReturn(403, static_cast<uint64_t>(VulkanGuiConsumerStatus::INCOMPLETE),
                                 stateBefore, m_frame.State(), m_transaction.targetGeneration,
                                 m_transaction.sequence,
                                 m_transaction.completionToken.timelineValue, 403, 1, 0,
                                 4, 2, false);
    return VulkanGuiConsumerStatus::INCOMPLETE;
  }
  if (resolverStatus == VulkanGuiTextureResolverPollStatus::PENDING)
  {
    RecordGuiConsumerFrameReturn(404, static_cast<uint64_t>(VulkanGuiConsumerStatus::PENDING),
                                 stateBefore, m_frame.State(), m_transaction.targetGeneration,
                                 m_transaction.sequence,
                                 m_transaction.completionToken.timelineValue, 404,
                                 static_cast<uint64_t>(VulkanGuiTextureResolverPollStatus::READY),
                                 static_cast<uint64_t>(resolverStatus), 5, 1, true);
    return VulkanGuiConsumerStatus::PENDING;
  }
  if (resolverStatus == VulkanGuiTextureResolverPollStatus::CONTAINED)
  {
    RecordGuiConsumerFrameReturn(405, static_cast<uint64_t>(VulkanGuiConsumerStatus::CONTAINED),
                                 stateBefore, m_frame.State(), m_transaction.targetGeneration,
                                 m_transaction.sequence,
                                 m_transaction.completionToken.timelineValue, 405,
                                 static_cast<uint64_t>(VulkanGuiTextureResolverPollStatus::READY),
                                 static_cast<uint64_t>(resolverStatus), 6, 0, false);
    return VulkanGuiConsumerStatus::CONTAINED;
  }
  if (resolverStatus == VulkanGuiTextureResolverPollStatus::FAILED)
  {
    RecordGuiConsumerFrameReturn(406, static_cast<uint64_t>(VulkanGuiConsumerStatus::FAILED),
                                 stateBefore, m_frame.State(), m_transaction.targetGeneration,
                                 m_transaction.sequence,
                                 m_transaction.completionToken.timelineValue, 406,
                                 static_cast<uint64_t>(VulkanGuiTextureResolverPollStatus::READY),
                                 static_cast<uint64_t>(resolverStatus), 6, 0, false);
    return VulkanGuiConsumerStatus::FAILED;
  }
  RecordGuiConsumerFrameReturn(407, static_cast<uint64_t>(VulkanGuiConsumerStatus::RECORDED),
                               stateBefore, m_frame.State(), m_transaction.targetGeneration,
                               m_transaction.sequence,
                               m_transaction.completionToken.timelineValue, 407,
                               static_cast<uint64_t>(VulkanGuiTextureResolverPollStatus::READY),
                               static_cast<uint64_t>(resolverStatus), 7, 2, false);
  return VulkanGuiConsumerStatus::RECORDED;
}

VulkanGuiConsumerStatus VulkanGuiConsumer::Poll(
    VulkanGuiTargetPool& pool, std::optional<VulkanGuiCompletedTargetLease>& lease) noexcept
{
  const auto stateBefore = m_frame.State();
  const auto status = Poll();
  if (stateBefore == VulkanGuiFrameExecutorState::FRAME_PENDING &&
      m_frame.State() == VulkanGuiFrameExecutorState::CONTAINED)
  {
    const auto disposition = pool.ContainGuiFrame(m_frame, m_transaction);
    if (disposition == VulkanGuiTargetPoolStatus::CONTAINED)
      m_pixelProbeSelection.reset();
    else
      CLog::Log(LOGERROR, "VULKAN-GUI-PROGRESS phase=CONTAINED_FRAME_DISPOSITION "
                         "result=REJECTED targetGeneration={} sequence={} completionToken={}",
                m_transaction.targetGeneration, m_transaction.sequence,
                m_transaction.completionToken.timelineValue);
  }
  if (m_frame.State() != VulkanGuiFrameExecutorState::COMPLETED)
  {
    RecordGuiConsumerFrameReturn(500, static_cast<uint64_t>(status), stateBefore,
                                 m_frame.State(), m_transaction.targetGeneration,
                                 m_transaction.sequence,
                                 m_transaction.completionToken.timelineValue, 500,
                                 static_cast<uint64_t>(VulkanGuiFrameExecutorState::COMPLETED),
                                 static_cast<uint64_t>(m_frame.State()), 1,
                                 status == VulkanGuiConsumerStatus::PENDING ? 1 : 2,
                                 status == VulkanGuiConsumerStatus::PENDING);
    return status;
  }
  const auto poolStatus =
      pool.CompleteGuiFrame(m_frame, m_transaction, m_materializationComplete, lease,
                            m_pixelProbeSelection ? &*m_pixelProbeSelection : nullptr);
  if (poolStatus == VulkanGuiTargetPoolStatus::ACQUIRED ||
      poolStatus == VulkanGuiTargetPoolStatus::CONTAINED)
    m_pixelProbeSelection.reset();
  if (poolStatus == VulkanGuiTargetPoolStatus::PIXEL_PROBE_PENDING)
  {
    RecordGuiConsumerFrameReturn(501, static_cast<uint64_t>(VulkanGuiConsumerStatus::PENDING),
                                 stateBefore, m_frame.State(), m_transaction.targetGeneration,
                                 m_transaction.sequence,
                                 m_transaction.completionToken.timelineValue, 501,
                                 static_cast<uint64_t>(VulkanGuiTargetPoolStatus::ACQUIRED),
                                 static_cast<uint64_t>(poolStatus), 2, 1, true);
    return VulkanGuiConsumerStatus::PENDING;
  }
  if (poolStatus == VulkanGuiTargetPoolStatus::CONTENT_INCOMPLETE)
  {
    RecordGuiConsumerFrameReturn(502, static_cast<uint64_t>(VulkanGuiConsumerStatus::INCOMPLETE),
                                 stateBefore, m_frame.State(), m_transaction.targetGeneration,
                                 m_transaction.sequence,
                                 m_transaction.completionToken.timelineValue, 502,
                                 static_cast<uint64_t>(VulkanGuiTargetPoolStatus::ACQUIRED),
                                 static_cast<uint64_t>(poolStatus), 3, 2, false);
    return VulkanGuiConsumerStatus::INCOMPLETE;
  }
  if (poolStatus != VulkanGuiTargetPoolStatus::ACQUIRED)
  {
    RecordGuiConsumerFrameReturn(503, static_cast<uint64_t>(VulkanGuiConsumerStatus::CONTAINED),
                                 stateBefore, m_frame.State(), m_transaction.targetGeneration,
                                 m_transaction.sequence,
                                 m_transaction.completionToken.timelineValue, 503,
                                 static_cast<uint64_t>(VulkanGuiTargetPoolStatus::ACQUIRED),
                                 static_cast<uint64_t>(poolStatus), 4, 0, false);
    return VulkanGuiConsumerStatus::CONTAINED;
  }
  RecordGuiConsumerFrameReturn(504, static_cast<uint64_t>(status), stateBefore,
                               m_frame.State(), m_transaction.targetGeneration,
                               m_transaction.sequence,
                               m_transaction.completionToken.timelineValue, 504,
                               static_cast<uint64_t>(VulkanGuiTargetPoolStatus::ACQUIRED),
                               static_cast<uint64_t>(poolStatus), 5, 2, false);
  return status;
}

std::optional<VulkanCompletedDrawTarget> VulkanGuiConsumer::TakeCompletedTarget() noexcept
{
  const auto stateBefore = m_frame.State();
  if (!m_materializationComplete)
  {
    // Consume and retire the completed GPU target without exposing it as
    // authoritative GUI content.
    static_cast<void>(m_frame.TakeCompletedTarget());
    RecordGuiConsumerFrameReturn(600, 0, stateBefore, m_frame.State(),
                                 m_transaction.targetGeneration, m_transaction.sequence,
                                 m_transaction.completionToken.timelineValue, 600,
                                 1, 0, 1, 2, false);
    return std::nullopt;
  }
  auto result = m_frame.TakeCompletedTarget();
  RecordGuiConsumerFrameReturn(601, result ? 1 : 0, stateBefore, m_frame.State(),
                               result ? result->targetGeneration : m_transaction.targetGeneration,
                               m_transaction.sequence,
                               m_transaction.completionToken.timelineValue, 601,
                               static_cast<uint64_t>(VulkanGuiFrameExecutorState::COMPLETED),
                               static_cast<uint64_t>(stateBefore), result ? 2 : 1,
                               result ? 2 : 0, false);
  return result;
}
} // namespace KODI::RENDERING::VULKAN
