#include "VulkanGuiTextureResolverTestHelpers.h"
#include "VulkanGuiTextureResolverTestAccess.h"
#include "rendering/vulkan/VulkanGuiLiveTextureAssociation.h"

#include "guilib/Texture.h"

#include <algorithm>
#include <array>
#include <memory>
#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;
using namespace KODI::RENDERING::VULKAN::TEST;

namespace KODI::RENDERING::VULKAN
{
struct VulkanGuiLiveTextureAssociationTestAccess
{
  // Model an admitted immutable source, but deliberately omit the encoded
  // owner so the real miss path must use the original allocation fallback.
  static void EnableDemand(VulkanGuiLiveTextureAssociation& association,
                           GUITextureSourceIdentity identity)
  {
    association.m_sources.at(identity).demandRecovery = true;
  }
  static void DeferDemand(VulkanGuiLiveTextureAssociation& association,
                          const CTexture& texture)
  {
    auto& entry = association.m_sources.at(texture.SourceIdentity());
    auto request = std::make_shared<VulkanGuiArtworkRecoveryRequest>();
    request->snapshot = entry.snapshot;
    request->completion = std::make_shared<VulkanGuiArtworkRecoveryCompletion>(
        texture.RecoveryObservationToken());
    request->demand = true;
    request->uploadProbe = true;
    association.DeferRecovery(entry, std::move(request), 0);
  }
  static void InstallTerminalRetiredDemand(VulkanGuiLiveTextureAssociation& association,
                                           const CTexture& texture)
  {
    auto& entry = association.m_sources.at(texture.SourceIdentity());
    auto metadata = entry.snapshot->AuthenticatedMetadata();
    ASSERT_TRUE(metadata);
    ASSERT_TRUE(texture.RetireDecodedArtwork(entry.snapshot->Pixels().data(),
                                             entry.snapshot->ExpectedPixelBytes()));
    entry.snapshot = std::make_shared<const VulkanGuiTextureSourceSnapshot>(std::move(*metadata));
    entry.demandRecovery = true;
    entry.retiredStorage = true;
    auto request = std::make_shared<VulkanGuiArtworkRecoveryRequest>();
    request->snapshot = entry.snapshot;
    request->completion = std::make_shared<VulkanGuiArtworkRecoveryCompletion>(
        texture.RecoveryObservationToken());
    request->submitted = true;
    request->demand = true;
    request->completion->Revoke();
    entry.recovery = std::move(request);
  }
  static size_t DeferredCount(const VulkanGuiLiveTextureAssociation& association)
  {
    return association.m_deferredRecoveryCount;
  }
};
}

namespace
{
class SourceTexture final : public CTexture
{
public:
  explicit SourceTexture(bool populate = true, XB_FMT format = XB_FMT_RGBA8)
    : CTexture(populate ? 2 : 0, populate ? 2 : 0, format)
  {
    const std::array<uint8_t, 16> pixels{1, 2, 3, 4, 5, 6, 7, 8,
                                         9, 10, 11, 12, 13, 14, 15, 16};
    if (populate)
      Update(2, 2, 8, format, pixels.data(), false);
  }
  void CreateTextureObject() override {}
  void DestroyTextureObject() override {}
  void LoadToGPU() override {}
  void BindToUnit(unsigned int) override {}
  void SetTestSwizzle(KD_TEX_SWIZ swizzle) { m_textureSwizzle = swizzle; }
  using CTexture::RetainQualifiedEncodedArtwork;
  using CTexture::CpuAllocationPolicy;
};

struct AssociationFixture : RESOLVER::Fixture
{
  explicit AssociationFixture(std::size_t capacity = 8)
    : RESOLVER::Fixture(capacity), association(*resolver) {}
  VulkanGuiLiveTextureAssociation association;
};
}

TEST(VulkanGuiLiveTextureIdentityTest, InstanceAndGenerationAreValidAndStable)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture texture;
  const auto first = texture.SourceIdentity();
  EXPECT_TRUE(first.IsValid());
  EXPECT_EQ(texture.SourceIdentity(), first);
  texture.SetScalingMethod(TEXTURE_SCALING::LINEAR);
  EXPECT_EQ(texture.SourceIdentity(), first);
  texture.SetScalingMethod(TEXTURE_SCALING::NEAREST);
  EXPECT_EQ(texture.SourceIdentity().instance, first.instance);
  EXPECT_GT(texture.SourceIdentity().generation.value, first.generation.value);
}

TEST(VulkanGuiLiveTextureAssociationTest, FirstAndRepeatedObservationShareOneSnapshot)
{
  ScopedVulkanGuiTextureTestServices services;
  AssociationFixture fixture;
  SourceTexture texture;
  const auto identity = texture.SourceIdentity();
  ASSERT_EQ(fixture.association.Resolve(texture).status, VulkanGuiTextureResolveStatus::PENDING);
  const auto snapshot = fixture.association.SnapshotIdentity(identity);
  ASSERT_NE(snapshot, 0U);
  ASSERT_EQ(fixture.association.Resolve(texture).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.association.SnapshotIdentity(identity), snapshot);
  EXPECT_EQ(fixture.association.AssociationCount(), 1U);
}

TEST(VulkanGuiLiveTextureAssociationTest, ResolverRetainsOnlySourcePublicationMetadata)
{
  ScopedVulkanGuiTextureTestServices services;
  AssociationFixture fixture;
  SourceTexture texture;
  const auto identity = texture.SourceIdentity();

  ASSERT_EQ(fixture.association.Resolve(texture).status, VulkanGuiTextureResolveStatus::PENDING);
  const auto associated = fixture.association.Snapshot(identity);
  ASSERT_TRUE(associated);
  EXPECT_TRUE(VulkanGuiTextureResolverTestAccess::HasSourceMetadata(
      *fixture.resolver, associated->Identity(), associated->SamplingPolicy()));
  // The association and this local observation are the only snapshot owners.
  EXPECT_EQ(associated.use_count(), 2);

  const std::array<uint8_t, 16> expected{1, 2, 3, 4, 5, 6, 7, 8,
                                         9, 10, 11, 12, 13, 14, 15, 16};
  EXPECT_TRUE(std::equal(expected.begin(), expected.end(), fixture.state.mapped.begin()));
}

TEST(VulkanGuiLiveTextureAssociationTest, MutationReplacesAndRetiresOldSnapshot)
{
  ScopedVulkanGuiTextureTestServices services;
  AssociationFixture fixture;
  SourceTexture texture;
  const auto oldIdentity = texture.SourceIdentity();
  ASSERT_EQ(fixture.association.Resolve(texture).status, VulkanGuiTextureResolveStatus::PENDING);
  const auto oldSnapshot = fixture.association.SnapshotIdentity(oldIdentity);
  texture.SetScalingMethod(TEXTURE_SCALING::NEAREST);
  const auto newIdentity = texture.SourceIdentity();
  ASSERT_NE(newIdentity, oldIdentity);
  ASSERT_EQ(fixture.association.Resolve(texture).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_NE(fixture.association.SnapshotIdentity(newIdentity), oldSnapshot);
  EXPECT_EQ(fixture.association.SnapshotIdentity(oldIdentity), 0U);
  EXPECT_EQ(fixture.association.AssociationCount(), 1U);
}

TEST(VulkanGuiLiveTextureAssociationTest, ContentMutationAdvancesGeneration)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture texture;
  const auto first = texture.SourceIdentity();
  const std::array<uint8_t, 16> replacement{};
  texture.Update(2, 2, 8, XB_FMT_RGBA8, replacement.data(), false);
  EXPECT_EQ(texture.SourceIdentity().instance, first.instance);
  EXPECT_GT(texture.SourceIdentity().generation.value, first.generation.value);
}

TEST(VulkanGuiLiveTextureIdentityTest, DirectPixelMutationKeepsInstanceAndAdvancesGeneration)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture texture;
  const auto initial = texture.SourceIdentity();

  texture.GetPixels()[0] = 0x7f;
  texture.MarkPixelsModified();

  const auto changed = texture.SourceIdentity();
  EXPECT_EQ(changed.instance, initial.instance);
  EXPECT_EQ(changed.generation.value, initial.generation.value + 1);
}

TEST(VulkanGuiLiveTextureAssociationTest, DistinctSourcesRemainDistinct)
{
  ScopedVulkanGuiTextureTestServices services;
  AssociationFixture fixture;
  SourceTexture first;
  SourceTexture second;
  ASSERT_NE(first.SourceInstanceIdentity(), second.SourceInstanceIdentity());
  ASSERT_EQ(fixture.association.Resolve(first).status, VulkanGuiTextureResolveStatus::PENDING);
  ASSERT_EQ(fixture.association.Resolve(second).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.association.AssociationCount(), 2U);
}

TEST(VulkanGuiLiveTextureAssociationTest, UnsupportedAndUnavailableSourcesFailClosed)
{
  ScopedVulkanGuiTextureTestServices services;
  AssociationFixture fixture;
  SourceTexture unsupported;
  unsupported.SetTestSwizzle(KD_TEX_SWIZ_RGB1);
  EXPECT_EQ(fixture.association.Resolve(unsupported).status, VulkanGuiTextureResolveStatus::UNSUPPORTED);

  SourceTexture unavailable(false);
  EXPECT_EQ(fixture.association.Resolve(unavailable).status, VulkanGuiTextureResolveStatus::INVALID_SOURCE);
}

TEST(VulkanGuiLiveTextureAssociationTest, AnimationFramesHaveDistinctInstances)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture frameOne;
  SourceTexture frameTwo;
  EXPECT_NE(frameOne.SourceInstanceIdentity(), frameTwo.SourceInstanceIdentity());
}

TEST(VulkanGuiLiveTextureAssociationTest, CpuSourceCanBeReleasedAfterCapture)
{
  ScopedVulkanGuiTextureTestServices services;
  AssociationFixture fixture;
  auto texture = std::make_unique<SourceTexture>();
  const auto identity = texture->SourceIdentity();
  ASSERT_EQ(fixture.association.Resolve(*texture).status, VulkanGuiTextureResolveStatus::PENDING);
  texture.reset();
  EXPECT_NE(fixture.association.SnapshotIdentity(identity), 0U);
}

TEST(VulkanGuiLiveTextureAssociationTest,
     DestroyedTextureRetiresAssociationAndDefersAcceptedUploadUntilCompletion)
{
  ScopedVulkanGuiTextureTestServices services;
  AssociationFixture fixture;
  auto texture = std::make_unique<SourceTexture>();
  const auto identity = texture->SourceIdentity();
  auto draw = fixture.association.ResolveForDraw(*texture);
  ASSERT_EQ(draw.status, VulkanGuiTextureResolveStatus::PENDING_DEPENDENCY);
  ASSERT_TRUE(draw.dependencyLease.IsValid());
  const auto snapshot = fixture.association.Snapshot(identity);
  ASSERT_TRUE(snapshot);
  ASSERT_EQ(fixture.state.imageCreates, 1);
  ASSERT_EQ(fixture.state.uploadCopies, 1);

  texture.reset();
  static_cast<void>(fixture.association.Poll());

  EXPECT_EQ(fixture.association.AssociationCount(), 0U);
  EXPECT_TRUE(draw.dependencyLease.IsValid());
  EXPECT_EQ(fixture.resolver->ResolveForDraw(snapshot).status,
            VulkanGuiTextureResolveStatus::INVALID_SOURCE);
  EXPECT_EQ(fixture.state.imageDestroys, 0);

  fixture.state.command.counter = fixture.completion->LastAllocatedValue();
  static_cast<void>(fixture.association.Poll());
  EXPECT_EQ(fixture.resolver->EntryCount(), 0U);
  EXPECT_TRUE(draw.dependencyLease.IsValid());
  EXPECT_EQ(fixture.resolver->Resolve(snapshot).status,
            VulkanGuiTextureResolveStatus::INVALID_SOURCE);
  EXPECT_EQ(fixture.state.imageDestroys, 0);
  draw.dependencyLease = {};
  EXPECT_EQ(fixture.state.imageDestroys, 1);
  EXPECT_EQ(fixture.state.descriptorFrees, 1);
}

TEST(VulkanGuiLiveTextureAssociationTest, RecoveryObservationRevokesOnPolicyMutationAndDestruction)
{
  ScopedVulkanGuiTextureTestServices services;
  auto texture = std::make_unique<SourceTexture>();
  EXPECT_TRUE(texture->RecoveryObservationToken().expired());
  ASSERT_TRUE(texture->PublishImmutablePixels());
  auto first = texture->RecoveryObservationToken();
  ASSERT_FALSE(first.expired());
  EXPECT_NE(texture->GetPixelsReadOnly(), nullptr);
  EXPECT_FALSE(first.expired());
  const auto content = texture->RecoveryContentRevision();
  texture->SetScalingMethod(TEXTURE_SCALING::NEAREST);
  EXPECT_EQ(texture->RecoveryContentRevision(), content);
  EXPECT_TRUE(first.expired());

  auto second = texture->RecoveryObservationToken();
  ASSERT_FALSE(second.expired());
  EXPECT_NE(texture->GetPixels(), nullptr);
  EXPECT_TRUE(second.expired());
  EXPECT_TRUE(texture->RecoveryObservationToken().expired());
  ASSERT_TRUE(texture->PublishImmutablePixels());
  auto third = texture->RecoveryObservationToken();
  ASSERT_FALSE(third.expired());
  texture.reset();
  EXPECT_TRUE(third.expired());
}

TEST(VulkanGuiLiveTextureAssociationTest, RecoveryCompletionCanBeConsumedExactlyOnce)
{
  auto observation = std::make_shared<const char>(0);
  VulkanGuiArtworkRecoveryCompletion completion(observation);
  auto pixels = std::make_shared<const uint8_t>(42);
  EXPECT_TRUE(completion.IsPending());
  EXPECT_FALSE(completion.Take());
  ASSERT_TRUE(completion.Publish(pixels));
  EXPECT_FALSE(completion.IsPending());
  EXPECT_FALSE(completion.Publish(pixels));
  auto taken = completion.Take();
  ASSERT_EQ(taken.get(), pixels.get());
  EXPECT_EQ(*taken, 42);
  EXPECT_TRUE(completion.IsTerminal());
  EXPECT_FALSE(completion.Take());
  EXPECT_FALSE(completion.Publish(pixels));
}

TEST(VulkanGuiLiveTextureAssociationTest, RecoveryCompletionRejectsExpiredGeneration)
{
  auto observation = std::make_shared<const char>(0);
  VulkanGuiArtworkRecoveryCompletion beforePublication(observation);
  VulkanGuiArtworkRecoveryCompletion afterPublication(observation);
  auto pixels = std::make_shared<const uint8_t>(42);
  std::weak_ptr<const uint8_t> weakPixels = pixels;
  ASSERT_TRUE(afterPublication.Publish(pixels));
  observation.reset();
  EXPECT_FALSE(beforePublication.Publish(pixels));
  EXPECT_FALSE(beforePublication.IsCurrent());
  pixels.reset();
  EXPECT_FALSE(afterPublication.Take());
  EXPECT_TRUE(afterPublication.IsTerminal());
  EXPECT_TRUE(weakPixels.expired());
}

TEST(VulkanGuiLiveTextureAssociationTest, RecoveryCompletionRevocationContainsLateOrReadyResult)
{
  auto observation = std::make_shared<const char>(0);
  VulkanGuiArtworkRecoveryCompletion queued(observation);
  VulkanGuiArtworkRecoveryCompletion ready(observation);
  auto pixels = std::make_shared<const uint8_t>(42);
  std::weak_ptr<const uint8_t> weakPixels = pixels;
  ASSERT_TRUE(ready.Publish(pixels));
  queued.Revoke();
  EXPECT_FALSE(queued.Publish(pixels));
  EXPECT_FALSE(queued.Take());
  pixels.reset();
  ready.Revoke();
  ready.Revoke();
  EXPECT_TRUE(ready.IsTerminal());
  EXPECT_FALSE(ready.Take());
  EXPECT_TRUE(weakPixels.expired());
}

TEST(VulkanGuiLiveTextureAssociationTest, RecoveryOutputReservationOutlivesJobUntilLastPixelLease)
{
  VulkanGuiArtworkRecoveryBudget budget;
  auto ownerA = std::make_shared<int>(1);
  auto ownerB = std::make_shared<int>(2);
  auto ownerC = std::make_shared<int>(3);
  const auto epoch = budget.ReleaseRevision();
  EXPECT_FALSE(budget.TryReserve(ownerA, 0));
  EXPECT_FALSE(budget.TryReserve(ownerA, VulkanGuiArtworkRecoveryBudget::MAX_BYTES + 1));
  auto jobA = budget.TryReserve(ownerA, VulkanGuiArtworkRecoveryBudget::MAX_BYTES);
  ASSERT_TRUE(jobA);
  EXPECT_FALSE(budget.TryReserve(ownerA, 1));
  auto jobB = budget.TryReserve(ownerB, VulkanGuiArtworkRecoveryBudget::MAX_BYTES);
  ASSERT_TRUE(jobB);
  EXPECT_FALSE(budget.TryReserve(ownerC, 1));
  EXPECT_EQ(budget.ReleaseRevision(), epoch);

  struct Payload
  {
    std::shared_ptr<VulkanGuiArtworkRecoveryBudget::Reservation> charge;
    uint8_t pixel{42};
  };
  auto observation = std::make_shared<const char>(0);
  VulkanGuiArtworkRecoveryCompletion completion(observation);
  auto payload = std::make_shared<Payload>(Payload{jobA});
  auto result = std::shared_ptr<const uint8_t>(payload, &payload->pixel);
  ASSERT_TRUE(completion.Publish(std::move(result)));
  payload.reset();
  jobA.reset(); // Completed job is gone; its output still owns the reservation.
  EXPECT_FALSE(budget.TryReserve(ownerC, 1));
  EXPECT_EQ(budget.ReleaseRevision(), epoch);

  auto pixels = completion.Take();
  ASSERT_TRUE(pixels);
  auto uploadLease = pixels;
  pixels.reset();
  EXPECT_FALSE(budget.TryReserve(ownerC, 1));
  uploadLease.reset();
  EXPECT_EQ(budget.ReleaseRevision(), epoch + 1);
  auto jobC = budget.TryReserve(ownerC, 1);
  ASSERT_TRUE(jobC);
  EXPECT_FALSE(budget.TryReserve(ownerA, 1));
  jobB.reset(); // Queued cancellation: no payload was ever produced.
  EXPECT_EQ(budget.ReleaseRevision(), epoch + 2);
  EXPECT_TRUE(budget.TryReserve(ownerA, 1));
}

TEST(VulkanGuiLiveTextureAssociationTest, DemandMetadataWaitsForReadyAndRestoresExactSourceOnMiss)
{
  ScopedVulkanGuiTextureTestServices services;
  AssociationFixture fixture(1);
  SourceTexture texture;
  ASSERT_TRUE(texture.PublishImmutablePixels());
  const auto identity = texture.SourceIdentity();
  ASSERT_EQ(fixture.association.Resolve(texture).status, VulkanGuiTextureResolveStatus::PENDING);
  const auto id = fixture.association.SnapshotIdentity(identity);
  std::weak_ptr<const VulkanGuiTextureSourceSnapshot> original = fixture.association.Snapshot(identity);
  VulkanGuiLiveTextureAssociationTestAccess::EnableDemand(fixture.association, identity);
  EXPECT_EQ(fixture.association.Resolve(texture).status, VulkanGuiTextureResolveStatus::PENDING);
  ASSERT_TRUE(fixture.association.Snapshot(identity)->HasDecodedPixels());
  fixture.Complete();
  ASSERT_EQ(fixture.association.Poll(), VulkanGuiTextureResolverPollStatus::READY);
  ASSERT_EQ(fixture.association.Resolve(texture).status, VulkanGuiTextureResolveStatus::READY);
  ASSERT_FALSE(fixture.association.Snapshot(identity)->HasDecodedPixels());
  EXPECT_TRUE(original.expired());
  EXPECT_NE(texture.GetPixelsReadOnly(), nullptr);
  EXPECT_EQ(fixture.association.Resolve(texture).status, VulkanGuiTextureResolveStatus::READY);
  EXPECT_EQ(fixture.state.uploadCopies, 1);

  // Evict the binding without a resident image, then exercise the actual
  // association's missing-encoded-owner fallback under the same identity.
  const auto other = fixture.Source();
  ASSERT_EQ(fixture.CompleteUpload(other), VulkanGuiTextureResolverPollStatus::READY);
  ASSERT_EQ(fixture.resolver->Resolve(fixture.association.Snapshot(identity)).status,
            VulkanGuiTextureResolveStatus::PIXELS_REQUIRED);
  ASSERT_EQ(fixture.association.Resolve(texture).status, VulkanGuiTextureResolveStatus::PENDING);
  const auto restored = fixture.association.Snapshot(identity);
  ASSERT_TRUE(restored->HasDecodedPixels());
  EXPECT_EQ(restored->Identity(), id);
  EXPECT_EQ(restored->Pixels().data(), texture.GetPixelsReadOnly());
  fixture.Complete();
  ASSERT_EQ(fixture.association.Poll(), VulkanGuiTextureResolverPollStatus::READY);
  EXPECT_EQ(fixture.association.Resolve(texture).status, VulkanGuiTextureResolveStatus::READY);
  EXPECT_TRUE(fixture.association.Snapshot(identity)->HasDecodedPixels());
  EXPECT_EQ(fixture.state.uploadCopies, 3);
}

TEST(VulkanGuiLiveTextureAssociationTest, DeferredDemandCoalescesUntilRevoked)
{
  ScopedVulkanGuiTextureTestServices services;
  AssociationFixture fixture(1);
  SourceTexture texture;
  ASSERT_TRUE(texture.PublishImmutablePixels());
  const auto identity = texture.SourceIdentity();
  ASSERT_EQ(fixture.association.Resolve(texture).status, VulkanGuiTextureResolveStatus::PENDING);
  VulkanGuiLiveTextureAssociationTestAccess::EnableDemand(fixture.association, identity);
  fixture.Complete();
  ASSERT_EQ(fixture.association.Poll(), VulkanGuiTextureResolverPollStatus::READY);
  ASSERT_EQ(fixture.association.Resolve(texture).status, VulkanGuiTextureResolveStatus::READY);
  ASSERT_FALSE(fixture.association.Snapshot(identity)->HasDecodedPixels());
  const auto id = fixture.association.SnapshotIdentity(identity);
  ASSERT_TRUE(fixture.resolver->EvictForRecoveryQualification(id));
  ASSERT_EQ(fixture.resolver->Resolve(fixture.association.Snapshot(identity)).status,
            VulkanGuiTextureResolveStatus::PIXELS_REQUIRED);

  // Model an already capacity-deferred request, using the production registration
  // path. Repeated draw demand must not restore original bytes or duplicate it.
  VulkanGuiLiveTextureAssociationTestAccess::DeferDemand(fixture.association, texture);
  ASSERT_EQ(VulkanGuiLiveTextureAssociationTestAccess::DeferredCount(fixture.association), 1);
  for (int i = 0; i < 3; ++i)
    EXPECT_EQ(fixture.association.Resolve(texture).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(VulkanGuiLiveTextureAssociationTestAccess::DeferredCount(fixture.association), 1);
  EXPECT_FALSE(fixture.association.Snapshot(identity)->HasDecodedPixels());
  EXPECT_EQ(fixture.state.uploadCopies, 1);

  fixture.association.RevokeArtworkRecovery();
  EXPECT_EQ(VulkanGuiLiveTextureAssociationTestAccess::DeferredCount(fixture.association), 0);
  EXPECT_EQ(fixture.association.Resolve(texture).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.association.SnapshotIdentity(identity), id);
  EXPECT_TRUE(fixture.association.Snapshot(identity)->HasDecodedPixels());
}


TEST(VulkanGuiLiveTextureAssociationTest, TerminalRetiredDemandRequestsReloadWithoutReconstruction)
{
  ScopedVulkanGuiTextureTestServices services;
  AssociationFixture fixture;
  SourceTexture texture(true, XB_FMT_A8R8G8B8);
  // Synthetic encoded lease; this test injects a terminal mailbox, not a decoder.
  texture.RetainQualifiedEncodedArtwork({1, 2, 3}, "image/png", 0, 0,
                                       CAspectRatio::CENTER, {64, true});
  ASSERT_TRUE(texture.PublishImmutablePixels());
  ASSERT_EQ(fixture.association.Resolve(texture).status, VulkanGuiTextureResolveStatus::PENDING);
  fixture.Complete();
  ASSERT_EQ(fixture.association.Poll(), VulkanGuiTextureResolverPollStatus::READY);
  const auto identity = texture.SourceIdentity();
  const auto id = fixture.association.SnapshotIdentity(identity);
  ASSERT_TRUE(fixture.resolver->EvictForRecoveryQualification(id));
  VulkanGuiLiveTextureAssociationTestAccess::InstallTerminalRetiredDemand(fixture.association,
                                                                         texture);
  ASSERT_TRUE(texture.HasRetiredArtwork());
  ASSERT_FALSE(texture.NeedsArtworkReload());
  for (int i = 0; i < 3; ++i)
    EXPECT_EQ(fixture.association.Resolve(texture).status,
              VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE);
  EXPECT_TRUE(texture.NeedsArtworkReload());
  EXPECT_FALSE(texture.RequestArtworkReload());
  EXPECT_EQ(texture.GetPixelsReadOnly(), nullptr);
  EXPECT_EQ(fixture.state.uploadCopies, 1);
  EXPECT_EQ(fixture.association.SnapshotIdentity(identity), id);
  // A fresh runtime must not resubmit this rejected source. It waits for the
  // loader to publish a replacement instance, with the old bytes still absent.
  VulkanGuiLiveTextureAssociation successor(*fixture.resolver);
  EXPECT_EQ(successor.Resolve(texture).status, VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE);
  EXPECT_NE(successor.SnapshotIdentity(identity), id);
  EXPECT_EQ(fixture.state.uploadCopies, 1);
}
