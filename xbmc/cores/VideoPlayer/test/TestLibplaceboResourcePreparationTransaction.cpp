/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboResourcePreparationTransaction.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboResourcePreparationOwner.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::VIDEO;
using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
class TestBackend final : public ILibplaceboBackend
{
public:
  TestBackend()
  {
    snapshot = {reinterpret_cast<pl_log>(1), reinterpret_cast<pl_gpu>(2),
                {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity{3}, 7}, {}, true,
                {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, 9}};
  }

  LibplaceboBackendSnapshot Snapshot() const override { return snapshot; }
  void Shutdown() override { snapshot.ready = false; }

  mutable LibplaceboBackendSnapshot snapshot;
};

class TestImporter final : public ILibplaceboFrameImporter
{
public:
  LibplaceboFrameImporterKind Kind() const override { return LibplaceboFrameImporterKind::SOFTWARE; }

  LibplaceboFrameImportAdmission CanImport(const LibplaceboFrameImportRequest& request) const override
  {
    ++canImportCalls;
    return request.IsStructurallyValid() && request.resource.IsPreparation()
               ? LibplaceboFrameImportAdmission::ACCEPTED
               : LibplaceboFrameImportAdmission::INVALID_REQUEST;
  }

  LibplaceboFrameImportResult Import(const LibplaceboFrameImportRequest& request) override
  {
    ++importCalls;
    if (failImport)
      return {LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt};

    LibplaceboImportedResourceLayout layout;
    layout.sourceLayoutKind = VideoSourceLayoutKind::SOFTWARE_PLANES;
    layout.decodedWidth = 64;
    layout.decodedHeight = 32;
    layout.sampleDepth = 8;
    layout.storageDepth = 8;
    layout.planes.push_back({0, 64, 32, 1, {PL_CHANNEL_R, PL_CHANNEL_NONE,
                                           PL_CHANNEL_NONE, PL_CHANNEL_NONE}});

    LibplaceboImportedResourceBundle imported{
        request.resource,
        request.expectedExecutionContext,
        Kind(),
        {{0, 64, 32}},
        LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED,
        std::move(layout)};
    struct pl_plane importedPlane{};
    importedPlane.texture = &texture;
    imported.planes.emplace_back(LibplaceboImportedImageDescriptor{0, 64, 32}, importedPlane,
                                 &texture);
    return {LibplaceboOperationStatus::SUCCESS, std::move(imported)};
  }

  LibplaceboOperationStatus Retire(LibplaceboImportedResourceBundle& imported,
                                   const LibplaceboBackendSnapshot&) override
  {
    ++retireCalls;
    retiredIdentity = imported.resource;
    if (failRetire)
      return LibplaceboOperationStatus::BACKEND_ERROR;
    return LibplaceboOperationStatus::SUCCESS;
  }

  mutable int canImportCalls{};
  int importCalls{};
  int retireCalls{};
  bool failImport{};
  bool failRetire{};
  std::optional<LibplaceboResourceIdentity> retiredIdentity;

private:
  pl_tex_t texture{};
};

LibplaceboResourcePreparationIdentity Identity(const TestBackend& backend)
{
  const auto snapshot = backend.Snapshot();
  return {snapshot.executionContext, snapshot.executionDomain, VideoPictureIdentity{1, 2, 3}, 4, 11};
}
} // namespace

TEST(TestLibplaceboResourcePreparationOwner, EnforcesGraphGenerationAndBoundsOutstandingResource)
{
  TestBackend backend;
  TestImporter importer;
  CLibplaceboResourcePreparationOwner owner{11};
  const auto identity = Identity(backend);

  auto evidence = owner.Prepare(backend, importer, std::make_shared<VideoPicture>(), identity);
  ASSERT_TRUE(evidence.IsQualified());
  EXPECT_EQ(owner.Identity(), identity);
  EXPECT_EQ(owner.Prepare(backend, importer, std::make_shared<VideoPicture>(), identity).status,
            LibplaceboOperationStatus::CPU_BUSY);
  EXPECT_EQ(owner.Commit(identity), LibplaceboOperationStatus::SUCCESS);

  const auto presentation = PresentationResourceLease::Primary(RenderFrameHandle{5, 9});
  auto handoff = owner.TransferToPresentation(identity, identity.sourcePicture, presentation);
  ASSERT_EQ(handoff.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(handoff.handoff);
  EXPECT_EQ(handoff.handoff->imported.resource, presentation);
  EXPECT_TRUE(owner.HasOutstandingResource());
  EXPECT_EQ(owner.Prepare(backend, importer, std::make_shared<VideoPicture>(), identity).status,
            LibplaceboOperationStatus::CPU_BUSY);
  EXPECT_EQ(importer.importCalls, 1);
  EXPECT_EQ(importer.retireCalls, 0);
  EXPECT_EQ(owner.TransferToPresentation(identity, identity.sourcePicture, presentation).status,
            LibplaceboOperationStatus::INVALID_REQUEST);
  EXPECT_EQ(owner.ConfirmPresentationHandoff(identity), LibplaceboOperationStatus::SUCCESS);
  EXPECT_FALSE(owner.HasOutstandingResource());
}

TEST(TestLibplaceboResourcePreparationOwner, RejectedPresentationHandoffReturnsToOwnerForRetirement)
{
  TestBackend backend;
  TestImporter importer;
  CLibplaceboResourcePreparationOwner owner{11};
  const auto identity = Identity(backend);
  ASSERT_TRUE(
      owner.Prepare(backend, importer, std::make_shared<VideoPicture>(), identity).IsQualified());
  ASSERT_EQ(owner.Commit(identity), LibplaceboOperationStatus::SUCCESS);

  const auto presentation = PresentationResourceLease::Primary(RenderFrameHandle{8, 12});
  auto handoff = owner.TransferToPresentation(identity, identity.sourcePicture, presentation);
  ASSERT_EQ(handoff.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(handoff.handoff);
  ASSERT_TRUE(owner.HasOutstandingResource());

  EXPECT_EQ(owner.RestoreRejectedHandoff(identity, identity.sourcePicture, presentation,
                                          handoff.handoff->imported),
            LibplaceboOperationStatus::SUCCESS);
  EXPECT_TRUE(handoff.handoff->imported.resource.IsPreparation());
  EXPECT_TRUE(owner.HasOutstandingResource());
  EXPECT_EQ(owner.Retire(), LibplaceboOperationStatus::SUCCESS);
  EXPECT_FALSE(owner.HasOutstandingResource());
  EXPECT_EQ(importer.importCalls, 1);
  EXPECT_EQ(importer.retireCalls, 1);
  ASSERT_TRUE(importer.retiredIdentity);
  EXPECT_TRUE(importer.retiredIdentity->IsPreparation());
}

TEST(TestLibplaceboResourcePreparationOwner, FailedRetirementRemainsOwnedUntilAcknowledged)
{
  TestBackend backend;
  TestImporter importer;
  importer.failRetire = true;
  CLibplaceboResourcePreparationOwner owner{11};
  const auto identity = Identity(backend);
  ASSERT_TRUE(
      owner.Prepare(backend, importer, std::make_shared<VideoPicture>(), identity).IsQualified());

  EXPECT_EQ(owner.Retire(), LibplaceboOperationStatus::BACKEND_ERROR);
  EXPECT_TRUE(owner.HasOutstandingResource());
  EXPECT_FALSE(owner.Prepare(backend, importer, std::make_shared<VideoPicture>(), identity)
                   .IsQualified());

  importer.failRetire = false;
  EXPECT_EQ(owner.Retire(), LibplaceboOperationStatus::SUCCESS);
  EXPECT_FALSE(owner.HasOutstandingResource());
  EXPECT_EQ(importer.retireCalls, 2);
}

TEST(TestLibplaceboResourcePreparationOwner, StaleGraphGenerationFailsBeforeImport)
{
  TestBackend backend;
  TestImporter importer;
  CLibplaceboResourcePreparationOwner owner{12};
  auto identity = Identity(backend);
  identity.graphGeneration = 13;

  const auto evidence = owner.Prepare(backend, importer, std::make_shared<VideoPicture>(), identity);
  EXPECT_EQ(evidence.status, LibplaceboOperationStatus::INVALID_REQUEST);
  EXPECT_EQ(importer.importCalls, 0);
  EXPECT_FALSE(owner.HasOutstandingResource());
}

TEST(TestLibplaceboResourcePreparationTransaction, ImportsExactResourceWithoutPresentationLease)
{
  TestBackend backend;
  TestImporter importer;
  CLibplaceboResourcePreparationTransaction transaction(backend, importer);

  auto picture = std::make_shared<VideoPicture>();
  const auto identity = Identity(backend);
  const auto evidence = transaction.Prepare(picture, identity);

  ASSERT_TRUE(evidence.IsQualified());
  EXPECT_EQ(evidence.identity, identity);
  EXPECT_EQ(transaction.State(), LibplaceboResourcePreparationState::PREPARED);
  EXPECT_EQ(importer.canImportCalls, 1);
  EXPECT_EQ(importer.importCalls, 1);
  EXPECT_FALSE(importer.retiredIdentity.has_value());
  EXPECT_EQ(transaction.Abort(), LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(importer.retireCalls, 1);
}

TEST(TestLibplaceboResourcePreparationTransaction, CommitKeepsResourceUnderOwnerUntilRetirement)
{
  TestBackend backend;
  TestImporter importer;
  CLibplaceboResourcePreparationTransaction transaction(backend, importer);
  const auto identity = Identity(backend);
  ASSERT_TRUE(transaction.Prepare(std::make_shared<VideoPicture>(), identity).IsQualified());

  EXPECT_EQ(transaction.Commit(), LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(transaction.Commit(), LibplaceboOperationStatus::INVALID_REQUEST);
  const auto* committed = transaction.CommittedResource();
  ASSERT_NE(committed, nullptr);
  EXPECT_TRUE(committed->resource.IsPreparation());
  EXPECT_EQ(committed->resource.preparation, identity);
  EXPECT_EQ(transaction.CommittedResource(), committed);
  EXPECT_EQ(importer.retireCalls, 0);
  EXPECT_EQ(transaction.Abort(), LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(importer.retireCalls, 1);
}

TEST(TestLibplaceboResourcePreparationTransaction, AbortRetiresImportedResourceExactlyOnce)
{
  TestBackend backend;
  TestImporter importer;
  CLibplaceboResourcePreparationTransaction transaction(backend, importer);
  const auto identity = Identity(backend);
  ASSERT_TRUE(transaction.Prepare(std::make_shared<VideoPicture>(), identity).IsQualified());

  EXPECT_EQ(transaction.Abort(), LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(transaction.Abort(), LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(transaction.State(), LibplaceboResourcePreparationState::ABORTED);
  EXPECT_EQ(importer.retireCalls, 1);
  ASSERT_TRUE(importer.retiredIdentity);
  EXPECT_TRUE(importer.retiredIdentity->IsPreparation());
}

TEST(TestLibplaceboResourcePreparationTransaction, StaleContextCannotCommitOrRetireResource)
{
  TestBackend backend;
  TestImporter importer;
  CLibplaceboResourcePreparationTransaction transaction(backend, importer);
  const auto identity = Identity(backend);
  ASSERT_TRUE(transaction.Prepare(std::make_shared<VideoPicture>(), identity).IsQualified());

  const auto original = backend.snapshot;
  ++backend.snapshot.executionContext.contextGeneration;
  EXPECT_EQ(transaction.Commit(), LibplaceboOperationStatus::STALE_CONTEXT);
  EXPECT_EQ(transaction.Abort(), LibplaceboOperationStatus::STALE_CONTEXT);
  EXPECT_EQ(transaction.State(), LibplaceboResourcePreparationState::RETIRE_PENDING);
  EXPECT_EQ(importer.retireCalls, 0);
  backend.snapshot = original;
  EXPECT_EQ(transaction.Abort(), LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(importer.retireCalls, 1);
}

TEST(TestLibplaceboResourcePreparationTransaction, FailedImportDoesNotBecomeQualified)
{
  TestBackend backend;
  TestImporter importer;
  importer.failImport = true;
  CLibplaceboResourcePreparationTransaction transaction(backend, importer);

  const auto evidence = transaction.Prepare(std::make_shared<VideoPicture>(), Identity(backend));
  EXPECT_FALSE(evidence.IsQualified());
  EXPECT_EQ(evidence.status, LibplaceboOperationStatus::BACKEND_ERROR);
  EXPECT_EQ(transaction.State(), LibplaceboResourcePreparationState::REJECTED);
  EXPECT_EQ(importer.retireCalls, 0);
}
