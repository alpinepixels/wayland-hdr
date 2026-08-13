/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderWork.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboFrameImporter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/OpenGLLibplaceboRenderTargetProvider.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
int g_log, g_gpu, g_format, g_texture, g_source;
pl_log Log() { return reinterpret_cast<pl_log>(&g_log); }
pl_gpu Gpu() { return reinterpret_cast<pl_gpu>(&g_gpu); }
pl_tex Texture(pl_gpu, const pl_tex_params*) { return reinterpret_cast<pl_tex>(&g_texture); }
void Destroy(pl_gpu, pl_tex* texture) { *texture = nullptr; }
pl_fmt Format(pl_gpu, enum pl_fmt_type, int, int, int, enum pl_fmt_caps)
{
  return reinterpret_cast<pl_fmt>(&g_format);
}
GraphicsExecutionContextIdentity Context(uint64_t generation = 7)
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity::UNKNOWN, generation};
}
LibplaceboBackendSnapshot Backend()
{
  return {Log(), Gpu(), Context(), {false, false, true, 0}, true,
          {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, 7}};
}
VideoPictureIdentity Presentation() { return {1, 2, 3}; }
PresentationResourceSet Resources()
{
  return PresentationResourceSet::SinglePrimary(Presentation(), {0, 4});
}
class Importer final : public ILibplaceboFrameImporter
{
public:
  LibplaceboFrameImporterKind Kind() const override { return LibplaceboFrameImporterKind::SOFTWARE; }
  LibplaceboFrameImportAdmission CanImport(const LibplaceboFrameImportRequest&) const override
  {
    return LibplaceboFrameImportAdmission::INVALID_REQUEST;
  }
  LibplaceboFrameImportResult Import(const LibplaceboFrameImportRequest&) override { return {}; }
  LibplaceboOperationStatus Retire(LibplaceboImportedResourceBundle&, const LibplaceboBackendSnapshot&) override
  {
    return LibplaceboOperationStatus::SUCCESS;
  }
};
LibplaceboImportedResourceBundle Imported(const PresentationResourceLease& lease)
{
  LibplaceboImportedResourceLayout layout{KODI::VIDEO::VideoSourceLayoutKind::SOFTWARE_PLANES,
                                          16, 16, 8, 8, 0, {{0, 16, 16, 1, {PL_CHANNEL_Y}}}};
  LibplaceboImportedResourceBundle bundle{lease, Context(), LibplaceboFrameImporterKind::SOFTWARE,
                                           {{0, 16, 16}},
                                           LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED,
                                           layout};
  pl_plane plane{};
  plane.texture = reinterpret_cast<pl_tex>(&g_source);
  plane.components = 1;
  plane.component_mapping[0] = PL_CHANNEL_Y;
  bundle.planes.push_back({{0, 16, 16}, plane, plane.texture});
  return bundle;
}
} // namespace

TEST(LibplaceboRenderExecutionTest, WorkReservationIsAtomicPendingAndExactlyReconciled)
{
  CLibplaceboRendererSlots slots(1);
  const auto resources = Resources();
  const auto slot = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(slot.IsAccepted());
  Importer importer;
  auto imported = Imported(resources.primary);
  ASSERT_EQ(slots.AttachImportedResource(slot.handle, resources.primary, Context(), imported, importer,
                                         Backend()), RendererSlotImportStatus::ACCEPTED);

  COpenGLLibplaceboRenderTargetProvider provider{{Format, Texture, Destroy}};
  const auto target = provider.Create(Backend(), {Context(), 16, 16});
  ASSERT_EQ(target.status, LibplaceboRenderTargetStatus::SUCCESS);
  CLibplaceboRenderWorkCoordinator coordinator;
  const auto reserved = coordinator.Reserve(slots, *target.target, slot.handle, Presentation(),
                                            resources.primary, Context());
  ASSERT_TRUE(reserved.IsAccepted());
  EXPECT_EQ(target.target->OutstandingUseCount(), 1U);
  ASSERT_EQ(slots.Retire(slot.handle, Context()), RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(slots.RetireImportedResource(slot.handle, resources.primary, Backend(), importer),
            RendererSlotTransitionStatus::PENDING_COMPLETION);
  EXPECT_TRUE(coordinator.ReconcileSyntheticCompletion(
      slots, *target.target, reserved, {Context(), reserved.work, RendererCompletionState::COMPLETE}));
  EXPECT_EQ(target.target->OutstandingUseCount(), 0U);
}
