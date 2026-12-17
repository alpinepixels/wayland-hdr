/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "windowing/wayland/KWinManualModeRequest.h"
#include "windowing/wayland/KWinNativeProxyRevalidation.h"
#include "windowing/wayland/KWinNativeConfigurationSubmission.h"
#include "windowing/wayland/KWinOutputPolicyProjection.h"
#include "windowing/wayland/KWinOutputTransactionCallbackOwner.h"
#include "windowing/wayland/KWinPhysicalDisplayAdaptation.h"
#include "windowing/wayland/KWinPhysicalModeCatalogue.h"

#include <algorithm>
#include <stdexcept>

#include <gtest/gtest.h>

using namespace KODI::WINDOWING::WAYLAND;
using namespace KODI::WINDOWING;

namespace
{
KWinOutputDeviceEvidence MakeDevice(const std::string& connector,
                                    std::uint64_t lifetime,
                                    std::uint64_t completedGeneration,
                                    std::uint64_t currentModeIdentity = 1)
{
  KWinOutputDeviceEvidence device{connector,
                                  "uuid-" + std::to_string(lifetime),
                                  "edid-" + std::to_string(lifetime),
                                  3840,
                                  2160,
                                  144000,
                                  false,
                                  lifetime,
                                  completedGeneration,
                                  true};
  device.modeCatalogueComplete = true;
  device.currentModeIdentity = currentModeIdentity;
  device.availableModes = {{3840, 2160, 144000, currentModeIdentity},
                           {3840, 2160, 23976, currentModeIdentity + 1},
                           {3840, 2160, 24000, currentModeIdentity + 2}};
  return device;
}

KWinSelectedOutputEvidence MakeSelection(const std::string& connector,
                                         std::uint64_t selectedGeneration = 12,
                                         std::uint64_t surfaceGeneration = 7,
                                         std::uint32_t outputGlobal = 42)
{
  return {connector, 3840, 2160, 144000, selectedGeneration, true, surfaceGeneration, outputGlobal};
}

struct SharedSnapshotFixture
{
  CKWinOutputObservationResolver resolver;
  CKWinPhysicalModeCataloguePublisher cataloguePublisher;
  KWinOutputDeviceEvidence device{MakeDevice("HDMI-A-1", 3, 5)};
  KWinSelectedOutputEvidence selection{MakeSelection("HDMI-A-1")};
  KWinSelectedOutputObservation observation;

  SharedSnapshotFixture()
  {
    device.replicationSourceKnown = true;
    device.completedAt = std::chrono::steady_clock::now();
    observation = resolver.Resolve(selection, {device});
    (void)cataloguePublisher.Update(observation);
  }

  [[nodiscard]] std::optional<QualifiedPhysicalDisplaySnapshot> Snapshot() const
  {
    if (!cataloguePublisher.Get())
      return std::nullopt;
    return BuildKWinPhysicalDisplaySnapshot(*cataloguePublisher.Get(), observation,
                                            {true, true, true, true, true}, 13);
  }
};

PhysicalDisplayModeIntent MakePlaybackIntent(
    const QualifiedPhysicalDisplaySnapshot& snapshot,
    DisplayModeRequestIdentity identity,
    const QualifiedPhysicalDisplayMode& target,
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() +
                                                     std::chrono::seconds{5})
{
  return {identity,
          DisplayModeRequestOrigin::PLAYBACK_POLICY,
          DisplayModeRequestPurpose::PLAYBACK_ADAPTATION,
          PlaybackSessionIdentity{9},
          snapshot.inventory.association,
          target,
          deadline,
          PlaybackContentRevision{4},
          DisplayAdaptationPolicyRevision{6}, {}, std::nullopt};
}

KWinManualModeRequest MakeManualRequest(const KWinQualifiedPhysicalModeCatalogue& catalogue,
                                        std::uint64_t sequence,
                                        const KWinQualifiedPhysicalMode& mode)
{
  return {sequence,
          catalogue.presentationSurfaceGeneration,
          catalogue.waylandOutputGlobal,
          catalogue.catalogueGeneration,
          catalogue.uuid,
          catalogue.edidDigest,
          catalogue.deviceLifetime,
          mode.nativeModeIdentity,
          mode.width,
          mode.height,
          mode.refreshMilliHz};
}

PhysicalDisplayTransactionIdentity MakeSharedTransaction(const DisplayModeRequestIdentity& request,
                                                         std::uint64_t transactionSequence)
{
  return {BackendScopedDisplayIdentity{"kwin-native-configuration-owner", "singleton"}, 13,
          transactionSequence, request};
}

PhysicalDisplayBackendCapabilities MakeAdaptationCapabilities()
{
  return {true, true, true, true, true};
}

KWinDisplayAdaptationAvailability MakeAvailability(bool manual = true, bool internal = true)
{
  KWinDisplayAdaptationAvailability availability;
  availability.capabilities = MakeAdaptationCapabilities();
  availability.physicalOutputAvailable = true;
  availability.currentModeExecutable = true;
  availability.manualRequestPermitted = manual;
  availability.internalRequestPermitted = internal;
  return availability;
}

} // namespace

TEST(TestKWinPhysicalModeCatalogue, UniqueSurfaceOutputPublishesExactCatalogue)
{
  CKWinOutputObservationResolver resolver;
  const auto observation =
      resolver.Resolve(MakeSelection("HDMI-A-1"), {MakeDevice("HDMI-A-1", 3, 5)});
  CKWinPhysicalModeCataloguePublisher publisher;

  EXPECT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::PUBLISHED);
  ASSERT_TRUE(publisher.Get());
  EXPECT_EQ(publisher.Get()->waylandOutputGlobal, 42u);
  EXPECT_EQ(publisher.Get()->presentationSurfaceGeneration, 7u);
  EXPECT_EQ(publisher.Get()->deviceLifetime, 3u);
  EXPECT_EQ(publisher.Get()->modes.size(), 3u);
  EXPECT_EQ(publisher.Get()->currentModeIdentity, 1u);
  EXPECT_TRUE(publisher.Get()->modes.front().current);
}

TEST(TestKWinPhysicalModeCatalogue, UnchangedObservationRetainsCompletedEvidenceAndModeStorage)
{
  CKWinOutputObservationResolver resolver;
  CKWinPhysicalModeCataloguePublisher publisher;
  const auto selection = MakeSelection("HDMI-A-1");
  auto device = MakeDevice("HDMI-A-1", 3, 5);
  device.completedAt = std::chrono::steady_clock::now();
  const std::vector<KWinOutputDeviceEvidence> devices{device};
  const auto& first = resolver.Resolve(selection, devices);
  ASSERT_TRUE(first.device);
  ASSERT_EQ(publisher.Update(first), KWinPhysicalModeCatalogueUpdate::PUBLISHED);
  const auto generation = first.publicationGeneration;
  const auto catalogueGeneration = publisher.Get()->catalogueGeneration;
  const auto evidenceStorage = reinterpret_cast<std::uintptr_t>(first.device->availableModes.data());
  const auto catalogueStorage = reinterpret_cast<std::uintptr_t>(publisher.Get()->modes.data());

  for (unsigned int i = 0; i < 100; ++i)
  {
    const auto& observation = resolver.Resolve(selection, devices);
    ASSERT_TRUE(observation.device);
    EXPECT_EQ(observation.publicationGeneration, generation);
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(observation.device->availableModes.data()),
              evidenceStorage);
    ASSERT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::UNCHANGED);
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(publisher.Get()->modes.data()), catalogueStorage);
    EXPECT_EQ(publisher.Get()->catalogueGeneration, catalogueGeneration);
  }

  // Changed completed colour evidence refreshes observation provenance without
  // replacing the unchanged native mode catalogue.
  device.hdrEnabled = true;
  ++device.completedGeneration;
  device.completedAt += std::chrono::milliseconds{1};
  const auto& changed = resolver.Resolve(selection, {device});
  ASSERT_TRUE(changed.device);
  EXPECT_GT(changed.publicationGeneration, generation);
  EXPECT_TRUE(changed.device->hdrEnabled);
  EXPECT_EQ(publisher.Update(changed), KWinPhysicalModeCatalogueUpdate::UNCHANGED);
  EXPECT_EQ(publisher.Get()->deviceCompletedGeneration, device.completedGeneration);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(publisher.Get()->modes.data()), catalogueStorage);

  // Never reuse an inventory if the physical current mode evidence is malformed.
  device.width = 1;
  const auto& invalid = resolver.Resolve(selection, {device});
  EXPECT_EQ(publisher.Update(invalid), KWinPhysicalModeCatalogueUpdate::INVALIDATED);
  EXPECT_FALSE(publisher.Get());
}

TEST(TestKWinPhysicalDisplayAdaptation, ReadersPinImmutablePublicationWithoutCopying)
{
  SharedSnapshotFixture fixture;
  CKWinPhysicalDisplayAdaptation adapter;
  auto availability = MakeAvailability();
  const auto publish = [&]()
  {
    return adapter.PublishObservedSnapshot(fixture.cataloguePublisher, fixture.resolver,
                                           availability, 13);
  };
  ASSERT_TRUE(publish());
  const auto first = adapter.Snapshot();
  ASSERT_TRUE(first);
  for (unsigned int i = 0; i < 100; ++i)
  {
    ASSERT_EQ(adapter.Snapshot(), first) << "PHYSICAL_DISPLAY_READ_MUST_PIN_PUBLICATION";
    EXPECT_FALSE(publish());
  }
  availability.nativeTransactionOutstanding = true;
  EXPECT_FALSE(publish());
  EXPECT_EQ(adapter.Snapshot(), first);
  EXPECT_TRUE(adapter.BackendStatus(true).transactionOutstanding);

  fixture.device.hdrEnabled = true;
  ++fixture.device.completedGeneration;
  fixture.device.completedAt += std::chrono::milliseconds{1};
  const auto& observed = fixture.resolver.Resolve(fixture.selection, {fixture.device});
  ASSERT_EQ(fixture.cataloguePublisher.Update(observed), KWinPhysicalModeCatalogueUpdate::UNCHANGED);
  ASSERT_TRUE(publish());
  const auto second = adapter.Snapshot();
  ASSERT_TRUE(second);
  EXPECT_NE(first, second);
  EXPECT_EQ(first->currentObservation->colour.hdrEnabled, std::optional<bool>{false});
  EXPECT_EQ(second->currentObservation->colour.hdrEnabled, std::optional<bool>{true});
  const auto& lost = fixture.resolver.Resolve(fixture.selection, {});
  ASSERT_EQ(fixture.cataloguePublisher.Update(lost), KWinPhysicalModeCatalogueUpdate::INVALIDATED);
  EXPECT_TRUE(publish());
  EXPECT_FALSE(adapter.Snapshot());
  EXPECT_EQ(second->currentObservation->colour.hdrEnabled, std::optional<bool>{true});
}

TEST(TestKWinPhysicalDisplayAdaptation, RetainsQualificationButRefreshesTransactionAvailability)
{
  SharedSnapshotFixture fixture;
  CKWinPhysicalDisplayAdaptation adapter;
  auto availability = MakeAvailability();
  const auto publish = [&]()
  {
    return adapter.PublishObservedSnapshot(fixture.cataloguePublisher, fixture.resolver,
                                           availability, 13);
  };
  ASSERT_TRUE(publish());
  ASSERT_TRUE(adapter.Snapshot());
  EXPECT_TRUE(adapter.BackendStatus(true).currentModeQualified);
  EXPECT_EQ(adapter.ObservedHdrEnabled(), std::optional<bool>{false});

  availability.nativeTransactionOutstanding = true;
  availability.internalRequestPermitted = false;
  for (unsigned int i = 0; i < 100; ++i)
    EXPECT_FALSE(publish());
  EXPECT_TRUE(adapter.BackendStatus(true).transactionOutstanding);
  EXPECT_FALSE(adapter.BackendStatus(true).newRequestsPermitted);
  EXPECT_TRUE(adapter.BackendStatus(true).currentModeQualified);

  fixture.device.hdrEnabled = true;
  ++fixture.device.completedGeneration;
  fixture.device.completedAt += std::chrono::milliseconds{1};
  auto& observed = fixture.resolver.Resolve(fixture.selection, {fixture.device});
  ASSERT_EQ(fixture.cataloguePublisher.Update(observed), KWinPhysicalModeCatalogueUpdate::UNCHANGED);
  EXPECT_TRUE(publish());
  EXPECT_EQ(adapter.ObservedHdrEnabled(), std::optional<bool>{true});
  EXPECT_FALSE(publish());

  // A completed mode change may precede the matching Wayland observation. It
  // must revoke executability until the selected mode is reconciled.
  const auto catalogueGeneration = fixture.cataloguePublisher.Get()->catalogueGeneration;
  fixture.device.refreshMilliHz = 23976;
  fixture.device.currentModeIdentity = 2;
  ++fixture.device.completedGeneration;
  fixture.device.completedAt += std::chrono::milliseconds{1};
  const auto& mismatch = fixture.resolver.Resolve(fixture.selection, {fixture.device});
  ASSERT_EQ(mismatch.status, KWinOutputObservationStatus::MODE_MISMATCH);
  ASSERT_EQ(fixture.cataloguePublisher.Update(mismatch), KWinPhysicalModeCatalogueUpdate::UNCHANGED);
  EXPECT_TRUE(publish());
  EXPECT_FALSE(adapter.BackendStatus(true).currentModeQualified);
  EXPECT_FALSE(adapter.Availability().currentModeExecutable);
  fixture.selection.refreshMilliHz = 23976;
  ++fixture.selection.selectedOutputGeneration;
  const auto& reconciled = fixture.resolver.Resolve(fixture.selection, {fixture.device});
  ASSERT_EQ(fixture.cataloguePublisher.Update(reconciled), KWinPhysicalModeCatalogueUpdate::UNCHANGED);
  EXPECT_EQ(fixture.cataloguePublisher.Get()->catalogueGeneration, catalogueGeneration);
  EXPECT_TRUE(publish());
  EXPECT_TRUE(adapter.BackendStatus(true).currentModeQualified);
  ASSERT_TRUE(adapter.Snapshot());
  EXPECT_EQ(adapter.Snapshot()->currentObservation->currentMode->refreshMilliHz, 23976);

  // Native capability changes refresh qualification without a new device batch.
  availability.capabilities.nativeModeSubmission = false;
  EXPECT_TRUE(publish());
  EXPECT_TRUE(adapter.BackendStatus(true).currentModeQualified);
  EXPECT_FALSE(adapter.BackendStatus(true).nativeExecutionAvailable);
  EXPECT_FALSE(adapter.Availability().currentModeExecutable);

  const auto& lost = fixture.resolver.Resolve(fixture.selection, {});
  ASSERT_EQ(fixture.cataloguePublisher.Update(lost), KWinPhysicalModeCatalogueUpdate::INVALIDATED);
  EXPECT_TRUE(publish());
  EXPECT_FALSE(adapter.Snapshot());
  EXPECT_FALSE(adapter.ObservedHdrEnabled().has_value());
  EXPECT_FALSE(adapter.BackendStatus(true).currentModeQualified);
  EXPECT_FALSE(adapter.Availability().physicalOutputAvailable);
  EXPECT_TRUE(adapter.BackendStatus(true).transactionOutstanding);
  EXPECT_FALSE(publish());
}

TEST(TestKWinPhysicalModeCatalogue, ThreeDisplaysRemainIsolatedToEnteredOutput)
{
  CKWinOutputObservationResolver resolver;
  const auto observation = resolver.Resolve(
      MakeSelection("HDMI-A-2", 18, 9, 92),
      {MakeDevice("HDMI-A-1", 1, 4), MakeDevice("HDMI-A-2", 2, 8), MakeDevice("HDMI-A-3", 3, 11)});

  const auto catalogue = BuildKWinQualifiedPhysicalModeCatalogue(observation);
  ASSERT_TRUE(catalogue);
  EXPECT_EQ(catalogue->connectorName, "HDMI-A-2");
  EXPECT_EQ(catalogue->deviceLifetime, 2u);
  EXPECT_EQ(catalogue->waylandOutputGlobal, 92u);
  EXPECT_EQ(catalogue->modes.size(), 3u);
}

TEST(TestKWinPhysicalModeCatalogue, PhysicalModeExtentIsNotDrawableOrScaledExtent)
{
  CKWinOutputObservationResolver resolver;
  auto device = MakeDevice("HDMI-A-1", 3, 5);
  device.height = 2161;
  device.availableModes.front().height = 2161;
  auto selection = MakeSelection("HDMI-A-1");
  selection.height = 2161;
  const auto observation = resolver.Resolve(selection, {device});
  const auto catalogue = BuildKWinQualifiedPhysicalModeCatalogue(observation);

  ASSERT_TRUE(catalogue);
  EXPECT_EQ(catalogue->modes.front().width, 3840);
  EXPECT_EQ(catalogue->modes.front().height, 2161);
  // The surface generation is association identity only; logical surface and
  // fractional-scale values are not used to alter physical mode dimensions.
  EXPECT_EQ(catalogue->presentationSurfaceGeneration, 7u);
}

TEST(TestKWinPhysicalModeCatalogue, ConfiguredMonitorCannotOverrideSurfaceAssociation)
{
  CKWinOutputObservationResolver resolver;
  // The resolver has no configured-monitor input. Only the surface-selected
  // connector can supply the device used for this catalogue.
  const auto observation = resolver.Resolve(
      MakeSelection("HDMI-A-3"), {MakeDevice("HDMI-A-1", 1, 4), MakeDevice("HDMI-A-3", 3, 9)});

  const auto catalogue = BuildKWinQualifiedPhysicalModeCatalogue(observation);
  ASSERT_TRUE(catalogue);
  EXPECT_EQ(catalogue->connectorName, "HDMI-A-3");
  EXPECT_EQ(catalogue->deviceLifetime, 3u);
}

TEST(TestKWinPhysicalModeCatalogue, AmbiguousSurfaceOrDeviceAssociationFailsClosed)
{
  CKWinOutputObservationResolver resolver;
  CKWinPhysicalModeCataloguePublisher publisher;
  auto current = resolver.Resolve(MakeSelection("HDMI-A-1"), {MakeDevice("HDMI-A-1", 3, 5)});
  ASSERT_EQ(publisher.Update(current), KWinPhysicalModeCatalogueUpdate::PUBLISHED);

  auto ambiguousSurface = MakeSelection("HDMI-A-1");
  ambiguousSurface.authoritative = false;
  current = resolver.Resolve(ambiguousSurface, {MakeDevice("HDMI-A-1", 3, 5)});
  EXPECT_EQ(current.status, KWinOutputObservationStatus::UNAVAILABLE);
  EXPECT_EQ(publisher.Update(current), KWinPhysicalModeCatalogueUpdate::INVALIDATED);
  EXPECT_FALSE(publisher.Get());

  current = resolver.Resolve(MakeSelection("HDMI-A-1"),
                             {MakeDevice("HDMI-A-1", 3, 5), MakeDevice("HDMI-A-1", 4, 1)});
  EXPECT_EQ(current.status, KWinOutputObservationStatus::AMBIGUOUS);
  EXPECT_EQ(publisher.Update(current), KWinPhysicalModeCatalogueUpdate::UNAVAILABLE);
}

TEST(TestKWinPhysicalModeCatalogue, DeviceRemovalInvalidatesPublishedCatalogue)
{
  CKWinOutputObservationResolver resolver;
  CKWinPhysicalModeCataloguePublisher publisher;
  auto observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {MakeDevice("HDMI-A-1", 3, 5)});
  ASSERT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::PUBLISHED);

  observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {});
  EXPECT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::INVALIDATED);
  EXPECT_FALSE(publisher.Get());
}

TEST(TestKWinPhysicalModeCatalogue, ModeRemovalReplacesCatalogueAndDropsIdentity)
{
  CKWinOutputObservationResolver resolver;
  CKWinPhysicalModeCataloguePublisher publisher;
  auto device = MakeDevice("HDMI-A-1", 3, 5);
  auto observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {device});
  ASSERT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::PUBLISHED);
  const auto previousGeneration = publisher.Get()->catalogueGeneration;

  device.completedGeneration = 6;
  device.availableModes.erase(device.availableModes.begin() + 1);
  observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {device});
  EXPECT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::REPLACED);
  ASSERT_TRUE(publisher.Get());
  EXPECT_GT(publisher.Get()->catalogueGeneration, previousGeneration);
  EXPECT_EQ(publisher.Get()->modes.size(), 2u);
  EXPECT_FALSE(std::any_of(publisher.Get()->modes.begin(), publisher.Get()->modes.end(),
                           [](const auto& mode) { return mode.nativeModeIdentity == 2; }));
}

TEST(TestKWinPhysicalModeCatalogue, DeviceLifetimeReplacementRejectsOldModeIdentity)
{
  CKWinOutputObservationResolver resolver;
  CKWinPhysicalModeCataloguePublisher publisher;
  auto observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {MakeDevice("HDMI-A-1", 3, 5)});
  ASSERT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::PUBLISHED);
  const auto oldLifetime = publisher.Get()->deviceLifetime;
  const auto oldModeIdentity = publisher.Get()->modes.front().nativeModeIdentity;

  observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {MakeDevice("HDMI-A-1", 8, 1)});
  EXPECT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::REPLACED);
  ASSERT_TRUE(publisher.Get());
  EXPECT_NE(publisher.Get()->deviceLifetime, oldLifetime);
  EXPECT_EQ(publisher.Get()->modes.front().nativeModeIdentity, oldModeIdentity);
  EXPECT_FALSE(publisher.Get()->deviceLifetime == oldLifetime &&
               publisher.Get()->modes.front().nativeModeIdentity == oldModeIdentity);
}

TEST(TestKWinPhysicalModeCatalogue, IncompleteDeviceOrModeCatalogueCannotQualify)
{
  CKWinOutputObservationResolver resolver;
  auto device = MakeDevice("HDMI-A-1", 3, 5);
  device.complete = false;
  auto observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {device});
  EXPECT_EQ(observation.status, KWinOutputObservationStatus::INCOMPLETE);
  EXPECT_FALSE(BuildKWinQualifiedPhysicalModeCatalogue(observation));

  device.complete = true;
  device.modeCatalogueComplete = false;
  observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {device});
  ASSERT_EQ(observation.status, KWinOutputObservationStatus::CURRENT);
  EXPECT_FALSE(BuildKWinQualifiedPhysicalModeCatalogue(observation));
}

TEST(TestKWinPhysicalModeCatalogue, InvalidOrAmbiguousNativeModeIdentityFailsClosed)
{
  CKWinOutputObservationResolver resolver;
  auto device = MakeDevice("HDMI-A-1", 3, 5);
  device.availableModes[1].nativeModeIdentity = 0;
  auto observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {device});
  EXPECT_FALSE(BuildKWinQualifiedPhysicalModeCatalogue(observation));

  device = MakeDevice("HDMI-A-1", 3, 6);
  device.availableModes[1].nativeModeIdentity = device.availableModes[0].nativeModeIdentity;
  observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {device});
  EXPECT_FALSE(BuildKWinQualifiedPhysicalModeCatalogue(observation));

  device = MakeDevice("HDMI-A-1", 3, 7);
  device.currentModeIdentity = 99;
  observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {device});
  EXPECT_FALSE(BuildKWinQualifiedPhysicalModeCatalogue(observation));
}

TEST(TestKWinPhysicalModeCatalogue, OutputGlobalReplacementChangesAuthority)
{
  CKWinOutputObservationResolver resolver;
  CKWinPhysicalModeCataloguePublisher publisher;
  auto observation =
      resolver.Resolve(MakeSelection("HDMI-A-1", 12, 7, 42), {MakeDevice("HDMI-A-1", 3, 5)});
  ASSERT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::PUBLISHED);
  const auto oldGeneration = publisher.Get()->catalogueGeneration;

  observation =
      resolver.Resolve(MakeSelection("HDMI-A-1", 12, 7, 43), {MakeDevice("HDMI-A-1", 3, 5)});
  EXPECT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::REPLACED);
  ASSERT_TRUE(publisher.Get());
  EXPECT_EQ(publisher.Get()->waylandOutputGlobal, 43u);
  EXPECT_GT(publisher.Get()->catalogueGeneration, oldGeneration);
}

TEST(TestKWinPhysicalModeCatalogue, FractionalAndExactRefreshModesRemainDistinct)
{
  CKWinOutputObservationResolver resolver;
  const auto observation =
      resolver.Resolve(MakeSelection("HDMI-A-1"), {MakeDevice("HDMI-A-1", 3, 5)});
  const auto catalogue = BuildKWinQualifiedPhysicalModeCatalogue(observation);
  ASSERT_TRUE(catalogue);
  EXPECT_EQ(catalogue->modes[1].refreshMilliHz, 23976);
  EXPECT_EQ(catalogue->modes[2].refreshMilliHz, 24000);
  EXPECT_NE(catalogue->modes[1].nativeModeIdentity, catalogue->modes[2].nativeModeIdentity);
}

TEST(TestKWinPhysicalModeCatalogue, UnrelatedObservationGenerationDoesNotRepublish)
{
  CKWinOutputObservationResolver resolver;
  CKWinPhysicalModeCataloguePublisher publisher;
  auto device = MakeDevice("HDMI-A-1", 3, 5);
  auto observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {device});
  ASSERT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::PUBLISHED);
  const auto generation = publisher.Get()->catalogueGeneration;

  device.completedGeneration = 6;
  observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {device});
  EXPECT_GT(observation.publicationGeneration, 1u);
  EXPECT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::UNCHANGED);
  ASSERT_TRUE(publisher.Get());
  EXPECT_EQ(publisher.Get()->catalogueGeneration, generation);
  EXPECT_EQ(publisher.Get()->deviceCompletedGeneration, 6u);
}

TEST(TestKWinPhysicalModeCatalogue, CurrentModeChangePreservesStableCatalogueIdentity)
{
  CKWinOutputObservationResolver resolver;
  CKWinPhysicalModeCataloguePublisher publisher;
  auto device = MakeDevice("HDMI-A-1", 3, 5);
  auto observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {device});
  ASSERT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::PUBLISHED);
  const auto catalogueGeneration = publisher.Get()->catalogueGeneration;

  device.width = 3840;
  device.height = 2160;
  device.refreshMilliHz = 23976;
  device.currentModeIdentity = 2;
  device.completedGeneration = 6;
  auto selected = MakeSelection("HDMI-A-1");
  selected.refreshMilliHz = 23976;
  observation = resolver.Resolve(selected, {device});

  EXPECT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::UNCHANGED);
  ASSERT_TRUE(publisher.Get());
  EXPECT_EQ(publisher.Get()->catalogueGeneration, catalogueGeneration);
  EXPECT_EQ(publisher.Get()->deviceCompletedGeneration, 6u);
  EXPECT_EQ(publisher.Get()->currentModeIdentity, 2u);
  EXPECT_TRUE(publisher.Get()->modes[1].current);
}

TEST(TestKWinPhysicalModeCatalogue, UnsupportedObservationRetainsFallbackAndRevokesCatalogue)
{
  CKWinOutputObservationResolver resolver;
  CKWinPhysicalModeCataloguePublisher publisher;
  auto observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {MakeDevice("HDMI-A-1", 3, 5)});
  ASSERT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::PUBLISHED);

  // No device protocol/completed snapshot is represented by an empty device list.
  observation = resolver.Resolve(KWinSelectedOutputEvidence{}, {});
  EXPECT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::INVALIDATED);
  EXPECT_FALSE(publisher.Get());
}

TEST(TestKWinPhysicalModeCatalogue, ReadOnlyCatalogueHasNoConfigurationSubmissionInput)
{
  CKWinOutputObservationResolver resolver;
  CKWinPhysicalModeCataloguePublisher publisher;
  const auto observation =
      resolver.Resolve(MakeSelection("HDMI-A-1"), {MakeDevice("HDMI-A-1", 3, 5)});

  EXPECT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::PUBLISHED);
  ASSERT_TRUE(publisher.Get());
  EXPECT_EQ(publisher.Get()->modes.size(), 3u);
  // The publisher accepts only completed observations and returns value data;
  // configuration owner/request APIs are not reachable from this boundary.
}

TEST(TestKWinPhysicalModeCatalogue, NativeRevalidationRequiresExactModeWitnesses)
{
  CKWinOutputObservationResolver resolver;
  const auto observation =
      resolver.Resolve(MakeSelection("HDMI-A-1"), {MakeDevice("HDMI-A-1", 3, 5)});
  ASSERT_EQ(observation.status, KWinOutputObservationStatus::CURRENT);

  KWinOutputRequest request;
  request.expectedUuid = observation.device->uuid;
  request.expectedEdidDigest = observation.device->edidDigest;
  request.expectedDeviceLifetime = observation.device->deviceLifetime;
  request.expectedDeviceGeneration = observation.device->completedGeneration;
  request.expectedPublicationGeneration = observation.publicationGeneration;
  request.expectedSelectedGeneration = observation.selectedOutputGeneration;
  request.expectedPresentationSurfaceGeneration = observation.presentationSurfaceGeneration;
  request.expectedWaylandOutputGlobal = observation.waylandOutputGlobal;
  request.expectedCatalogueGeneration = 1;
  request.changeMode = true;
  request.targetMode = {3840, 2160, 23976, 2};

  KWinOutputRequestResult proposal;
  proposal.decision = KWinOutputRequestDecision::PROPOSED;
  proposal.changeMode = true;
  proposal.mode = request.targetMode;

  KWinNativeDeviceView native;
  native.published = *observation.device;
  native.proxyValid = true;
  native.publishedComplete = true;
  for (const auto& mode : observation.device->availableModes)
  {
    native.modes.push_back({{mode.width, mode.height, mode.refreshMilliHz},
                            true,
                            false,
                            true,
                            true,
                            mode.nativeModeIdentity});
  }

  EXPECT_EQ(ValidateKWinNativeView(observation, request, proposal, native),
            KWinNativeValidation::ACCEPT);

  native.modes[1].nativeModeIdentity = 99;
  EXPECT_EQ(ValidateKWinNativeView(observation, request, proposal, native),
            KWinNativeValidation::STALE);

  native.modes[1].nativeModeIdentity = native.modes[0].nativeModeIdentity;
  EXPECT_EQ(ValidateKWinNativeView(observation, request, proposal, native),
            KWinNativeValidation::NOT_READY);
}

TEST(TestKWinPhysicalModeCatalogue, DuplicateNumericModesUseRequestedNativeIdentity)
{
  CKWinOutputObservationResolver resolver;
  auto device = MakeDevice("HDMI-A-1", 3, 5, 1);
  device.availableModes[2] = {3840, 2160, 144000, 3};
  auto observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {device});
  ASSERT_EQ(observation.status, KWinOutputObservationStatus::CURRENT);

  auto physicalCatalogue = BuildKWinQualifiedPhysicalModeCatalogue(observation);
  ASSERT_TRUE(physicalCatalogue);
  physicalCatalogue->catalogueGeneration = 9;
  EXPECT_EQ(physicalCatalogue->modes[0].width, physicalCatalogue->modes[2].width);
  EXPECT_EQ(physicalCatalogue->modes[0].height, physicalCatalogue->modes[2].height);
  EXPECT_EQ(physicalCatalogue->modes[0].refreshMilliHz,
            physicalCatalogue->modes[2].refreshMilliHz);
  EXPECT_NE(physicalCatalogue->modes[0].nativeModeIdentity,
            physicalCatalogue->modes[2].nativeModeIdentity);

  KWinOutputRequest request;
  request.expectedUuid = observation.device->uuid;
  request.expectedEdidDigest = observation.device->edidDigest;
  request.expectedDeviceLifetime = observation.device->deviceLifetime;
  request.expectedDeviceGeneration = observation.device->completedGeneration;
  request.expectedPublicationGeneration = observation.publicationGeneration;
  request.expectedSelectedGeneration = observation.selectedOutputGeneration;
  request.expectedCatalogueGeneration = 9;
  request.expectedPresentationSurfaceGeneration = observation.presentationSurfaceGeneration;
  request.expectedWaylandOutputGlobal = observation.waylandOutputGlobal;
  request.changeMode = true;
  request.targetMode = {3840, 2160, 144000, 3};
  auto proposal = ResolveKWinObservedRequest(observation, *physicalCatalogue, request, false, false);
  ASSERT_EQ(proposal.decision, KWinOutputRequestDecision::PROPOSED);
  EXPECT_EQ(proposal.mode.nativeModeIdentity, 3u);

  KWinNativeDeviceView native;
  native.published = *observation.device;
  native.proxyValid = true;
  native.publishedComplete = true;
  for (const auto& mode : observation.device->availableModes)
    native.modes.push_back({{mode.width, mode.height, mode.refreshMilliHz}, true, false,
                            true, true, mode.nativeModeIdentity});
  EXPECT_EQ(ValidateKWinNativeView(observation, request, proposal, native),
            KWinNativeValidation::ACCEPT);
  native.modes[2].nativeModeIdentity = 4;
  EXPECT_EQ(ValidateKWinNativeView(observation, request, proposal, native),
            KWinNativeValidation::STALE);
}

TEST(TestKWinPhysicalModeCatalogue, NativeValidationRequiresCurrentSurfaceAuthority)
{
  CKWinOutputObservationResolver resolver;
  auto observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {MakeDevice("HDMI-A-1", 3, 5)});
  observation.waylandOutputGlobal = 0;

  KWinOutputRequest request;
  request.changeMode = true;
  request.targetMode = {3840, 2160, 23976, 2};
  KWinOutputRequestResult proposal;
  proposal.decision = KWinOutputRequestDecision::PROPOSED;
  proposal.changeMode = true;
  proposal.mode = request.targetMode;
  KWinNativeDeviceView native;
  EXPECT_EQ(ValidateKWinNativeView(observation, request, proposal, native),
            KWinNativeValidation::NOT_READY);
}

namespace
{
KWinTransactionOutput MakeTransactionOutput(std::uint64_t generation,
                                            std::uint64_t modeIdentity,
                                            int width,
                                            int height,
                                            int refresh)
{
  KWinTransactionOutput output;
  output.identity = {"uuid-1", "edid-1", 3};
  output.deviceGeneration = generation;
  output.publicationGeneration = generation;
  output.catalogueGeneration = 9;
  output.presentationSurfaceGeneration = 7;
  output.waylandOutputGlobal = 42;
  output.currentModeIdentity = modeIdentity;
  output.width = width;
  output.height = height;
  output.refreshMilliHz = refresh;
  output.observedAt = std::chrono::steady_clock::now();
  return output;
}

KWinTransactionIntent MakeModeIntent(std::uint64_t modeIdentity,
                                     int width,
                                     int height,
                                     int refresh)
{
  KWinTransactionIntent intent;
  intent.changeMode = true;
  intent.width = width;
  intent.height = height;
  intent.refreshMilliHz = refresh;
  intent.targetNativeModeIdentity = modeIdentity;
  return intent;
}

KWinQualifiedPhysicalModeCatalogue MakeManualCatalogue()
{
  KWinQualifiedPhysicalModeCatalogue catalogue;
  catalogue.catalogueGeneration = 9;
  catalogue.presentationSurfaceGeneration = 7;
  catalogue.waylandOutputGlobal = 42;
  catalogue.deviceLifetime = 3;
  catalogue.deviceCompletedGeneration = 5;
  catalogue.currentModeIdentity = 1;
  catalogue.connectorName = "HDMI-A-1";
  catalogue.uuid = "uuid-1";
  catalogue.edidDigest = "edid-1";
  catalogue.replicationSourceKnown = true;
  catalogue.modes = {{1, 3840, 2160, 144000, true},
                     {2, 4096, 2160, 60000, false},
                     {3, 3840, 2160, 144000, false}};
  return catalogue;
}

std::vector<KWinOutputDeviceEvidence> MakeManualInventory()
{
  auto selected = MakeDevice("HDMI-A-1", 3, 5, 1);
  selected.uuid = "uuid-1";
  selected.edidDigest = "edid-1";
  selected.replicationSourceKnown = true;
  auto other = MakeDevice("DP-1", 4, 2, 1);
  other.replicationSourceKnown = true;
  return {selected, other};
}
} // namespace

TEST(TestKWinManualModeRequest, ParsesExactRequestAndKeepsActuationExplicitlyGated)
{
  const auto request = ParseKWinManualModeRequest(
      "17 7 42 9 uuid-1 edid-1 3 2 4096 2160 60000\n");
  ASSERT_TRUE(request);
  EXPECT_EQ(request->requestSequence, 17u);
  EXPECT_EQ(request->presentationSurfaceGeneration, 7u);
  EXPECT_EQ(request->waylandOutputGlobal, 42u);
  EXPECT_EQ(request->catalogueGeneration, 9u);
  EXPECT_EQ(request->uuid, "uuid-1");
  EXPECT_EQ(request->edidDigest, "edid-1");
  EXPECT_EQ(request->deviceLifetime, 3u);
  EXPECT_EQ(request->nativeModeIdentity, 2u);
  EXPECT_EQ(request->width, 4096);
  EXPECT_EQ(request->height, 2160);
  EXPECT_EQ(request->refreshMilliHz, 60000);

  EXPECT_FALSE(ParseKWinManualModeRequest("17 7 42 9 uuid-1 edid-1 3 2 4096 2160"));
  EXPECT_FALSE(ParseKWinManualModeRequest(
      "17 7 42 9 uuid-1 edid-1 3 2 4096 2160 60000 extra"));
  EXPECT_FALSE(ParseKWinManualModeRequest("17 7 42 9 uuid-1 edid-1 -3 2 4096 2160 60000"));
  EXPECT_FALSE(ParseKWinManualModeRequest("17 7 42 9 uuid-1 edid-1 3 2 4096 2160 0"));
  EXPECT_FALSE(ParseKWinManualModeRequest(
      "17 7 42 9 uuid-1 edid-1 3 2 2147483648 2160 60000"));
  EXPECT_FALSE(ParseKWinManualModeRequest(
      "17 7 42 9 uuid-1 edid-1 3 2 4096 2160 60000 18"));

  EXPECT_FALSE(KWinNativeTransactionGateEnabled(nullptr));
  EXPECT_FALSE(KWinNativeTransactionGateEnabled("1"));
  EXPECT_FALSE(KWinNativeTransactionGateEnabled("QUALIFIED_MANUAL"));
  EXPECT_TRUE(KWinNativeTransactionGateEnabled("QUALIFIED_MANUAL_REQUESTS"));
  EXPECT_TRUE(KWinRequestSequenceIsNew(*request, 16));
  EXPECT_FALSE(KWinRequestSequenceIsNew(*request, 17));
}

TEST(TestKWinManualModeRequest, ManualPermissionDoesNotAuthorizePlaybackOrigins)
{
  EXPECT_FALSE(KWinPhysicalModeRequestPermissionEnabled(
      DisplayModeRequestOrigin::PLAYBACK_POLICY, false));
  EXPECT_FALSE(KWinPhysicalModeRequestPermissionEnabled(
      DisplayModeRequestOrigin::PLAYBACK_POLICY, true));
  EXPECT_FALSE(KWinPhysicalModeRequestPermissionEnabled(
      DisplayModeRequestOrigin::PLAYBACK_SESSION_RESTORATION, true));
  EXPECT_TRUE(KWinPhysicalModeRequestPermissionEnabled(
      DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL, true));
  EXPECT_FALSE(KWinPhysicalModeRequestPermissionEnabled(
      DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL, false));
}

TEST(TestKWinManualModeRequest, PlaybackPermissionIsIndependentOfManualRequestFileGate)
{
  EXPECT_FALSE(KWinPlaybackModeRequestPermissionEnabled(false));
  EXPECT_TRUE(KWinPlaybackModeRequestPermissionEnabled(true));
}

TEST(TestKWinManualModeRequest, RequiresExactAuthorityAndNativeModeFacts)
{
  const auto request = ParseKWinManualModeRequest(
      "17 7 42 9 uuid-1 edid-1 3 2 4096 2160 60000");
  ASSERT_TRUE(request);
  const auto catalogue = MakeManualCatalogue();
  const auto inventory = MakeManualInventory();
  const KWinQualifiedPhysicalMode* target{};

  EXPECT_EQ(ValidateKWinManualModeRequest(*request, true, catalogue, inventory, target),
            KWinManualModeRequestStatus::ACCEPT);
  ASSERT_NE(target, nullptr);
  EXPECT_EQ(target->nativeModeIdentity, 2u);

  auto stale = *request;
  ++stale.catalogueGeneration;
  EXPECT_EQ(ValidateKWinManualModeRequest(stale, true, catalogue, inventory, target),
            KWinManualModeRequestStatus::STALE_AUTHORITY);
  stale = *request;
  ++stale.presentationSurfaceGeneration;
  EXPECT_EQ(ValidateKWinManualModeRequest(stale, true, catalogue, inventory, target),
            KWinManualModeRequestStatus::STALE_AUTHORITY);
  stale = *request;
  ++stale.deviceLifetime;
  EXPECT_EQ(ValidateKWinManualModeRequest(stale, true, catalogue, inventory, target),
            KWinManualModeRequestStatus::STALE_AUTHORITY);
  stale = *request;
  ++stale.width;
  EXPECT_EQ(ValidateKWinManualModeRequest(stale, true, catalogue, inventory, target),
            KWinManualModeRequestStatus::MODE_NOT_FOUND);

  EXPECT_EQ(ValidateKWinManualModeRequest(*request, false, catalogue, inventory, target),
            KWinManualModeRequestStatus::DISABLED);

  auto ambiguousCatalogue = catalogue;
  ambiguousCatalogue.modes.push_back({2, 4096, 2160, 60000, false});
  EXPECT_EQ(ValidateKWinManualModeRequest(*request, true, ambiguousCatalogue, inventory, target),
            KWinManualModeRequestStatus::AMBIGUOUS_MODE);
}

TEST(TestKWinManualModeRequest, RejectsMirroredAndUnknownPhysicalRelationships)
{
  const auto request = ParseKWinManualModeRequest(
      "17 7 42 9 uuid-1 edid-1 3 2 4096 2160 60000");
  ASSERT_TRUE(request);
  const auto catalogue = MakeManualCatalogue();
  auto inventory = MakeManualInventory();
  const KWinQualifiedPhysicalMode* target{};

  inventory[0].replicationSourceKnown = false;
  EXPECT_EQ(ValidateKWinManualModeRequest(*request, true, catalogue, inventory, target),
            KWinManualModeRequestStatus::OUTPUT_REPLICATED);
  inventory = MakeManualInventory();
  inventory[0].replicationSourceUuid = "uuid-source";
  EXPECT_EQ(ValidateKWinManualModeRequest(*request, true, catalogue, inventory, target),
            KWinManualModeRequestStatus::OUTPUT_REPLICATED);
  inventory = MakeManualInventory();
  inventory[1].replicationSourceUuid = "uuid-1";
  EXPECT_EQ(ValidateKWinManualModeRequest(*request, true, catalogue, inventory, target),
            KWinManualModeRequestStatus::OUTPUT_REPLICATED);
}

TEST(TestKWinManualModeTransaction, AckAndPhysicalConfirmationAreSeparate)
{
  KWinOutputTransactionCallbackOwner owner;
  const auto baseline = MakeTransactionOutput(5, 1, 3840, 2160, 144000);
  ASSERT_TRUE(owner.Begin(17, baseline, MakeModeIntent(2, 4096, 2160, 60000)));
  const auto callbacks = owner.MakeCallbacks(17);
  ASSERT_TRUE(owner.MarkSubmitted(17));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::SUBMITTED);
  EXPECT_TRUE(callbacks.applied());
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::ACKED);
  EXPECT_FALSE(owner.VerifiedObservation(17));
  EXPECT_FALSE(callbacks.applied());
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::ACKED);

  const auto exact = MakeTransactionOutput(6, 2, 4096, 2160, 60000);
  EXPECT_TRUE(owner.Observe(17, exact));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::VERIFIED);
  const auto witness = owner.VerifiedObservation(17);
  ASSERT_TRUE(witness);
  EXPECT_EQ(witness->deviceGeneration, exact.deviceGeneration);
  EXPECT_EQ(witness->currentModeIdentity, exact.currentModeIdentity);
  EXPECT_EQ(witness->observedAt, exact.observedAt);
}

TEST(TestKWinManualModeTransaction, AppliedCallbackPublishesExactCachedVerificationWitness)
{
  KWinOutputTransactionCallbackOwner owner;
  const auto baseline = MakeTransactionOutput(5, 1, 3840, 2160, 144000);
  const auto completedBeforeAck = MakeTransactionOutput(6, 2, 4096, 2160, 60000);
  ASSERT_TRUE(owner.Begin(18, baseline, MakeModeIntent(2, 4096, 2160, 60000)));
  ASSERT_TRUE(owner.MarkSubmitted(18));
  EXPECT_FALSE(owner.Observe(18, completedBeforeAck));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::SUBMITTED);
  const auto callbacks = owner.MakeCallbacks(18);
  ASSERT_TRUE(callbacks.applied());
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::VERIFIED);
  const auto witness = owner.VerifiedObservation(18);
  ASSERT_TRUE(witness);
  EXPECT_EQ(witness->deviceGeneration, completedBeforeAck.deviceGeneration);
  EXPECT_EQ(witness->publicationGeneration, completedBeforeAck.publicationGeneration);
  EXPECT_EQ(witness->currentModeIdentity, completedBeforeAck.currentModeIdentity);
  EXPECT_EQ(witness->observedAt, completedBeforeAck.observedAt);
}

TEST(TestKWinManualModeTransaction, PreAckMismatchReplayDoesNotBecomePostAckFailure)
{
  KWinOutputTransactionCallbackOwner owner;
  const auto baseline = MakeTransactionOutput(5, 1, 3840, 2160, 144000);
  ASSERT_TRUE(owner.Begin(19, baseline, MakeModeIntent(2, 4096, 2160, 60000)));
  ASSERT_TRUE(owner.MarkSubmitted(19));
  auto firstMismatch = MakeTransactionOutput(6, 3, 3840, 2160, 144000);
  EXPECT_FALSE(owner.Observe(19, firstMismatch));
  const auto callbacks = owner.MakeCallbacks(19);
  ASSERT_TRUE(callbacks.applied());
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::ACKED);

  EXPECT_FALSE(owner.Observe(19, firstMismatch));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::ACKED);

  auto completedBeforeAckButReadLater =
      MakeTransactionOutput(7, 3, 3840, 2160, 144000);
  completedBeforeAckButReadLater.observedAt = std::chrono::steady_clock::now() -
                                               std::chrono::seconds{1};
  EXPECT_FALSE(owner.Observe(19, completedBeforeAckButReadLater));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::ACKED);

  const auto newPostAckMismatch = MakeTransactionOutput(8, 3, 3840, 2160, 144000);
  EXPECT_FALSE(owner.Observe(19, newPostAckMismatch));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::FAILED);
}

TEST(TestKWinManualModeTransaction, TimeoutAndSupersessionKeepLateOutcomeReconciliable)
{
  KWinOutputTransactionCallbackOwner owner;
  const auto baseline = MakeTransactionOutput(5, 1, 3840, 2160, 144000);
  ASSERT_TRUE(owner.Begin(17, baseline, MakeModeIntent(2, 4096, 2160, 60000)));
  const auto oldCallbacks = owner.MakeCallbacks(17);
  ASSERT_TRUE(owner.MarkSubmitted(17));
  ASSERT_TRUE(owner.MarkTimedOut(17));
  ASSERT_TRUE(owner.MarkSuperseded(17));
  EXPECT_TRUE(owner.TimedOut());
  EXPECT_TRUE(owner.Superseded());
  EXPECT_FALSE(owner.Begin(18, baseline, MakeModeIntent(3, 3840, 2160, 120000)));

  EXPECT_TRUE(oldCallbacks.applied());
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::ACKED);
  EXPECT_TRUE(owner.Observe(17, MakeTransactionOutput(6, 2, 4096, 2160, 60000)));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::VERIFIED);

  ASSERT_TRUE(owner.Begin(18, MakeTransactionOutput(6, 2, 4096, 2160, 60000),
                          MakeModeIntent(3, 3840, 2160, 120000)));
  const auto nextCallbacks = owner.MakeCallbacks(18);
  EXPECT_FALSE(oldCallbacks.applied());
  ASSERT_TRUE(owner.MarkSubmitted(18));
  EXPECT_TRUE(nextCallbacks.failed());
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::FAILED);
  EXPECT_FALSE(nextCallbacks.applied());
}

TEST(TestKWinManualModeTransaction, ForwardAndReverseRequireExactPhysicalModeIdentity)
{
  KWinOutputTransactionCallbackOwner owner;
  ASSERT_TRUE(owner.Begin(31, MakeTransactionOutput(5, 1, 3840, 2160, 144000),
                          MakeModeIntent(2, 4096, 2160, 60000)));
  const auto forward = owner.MakeCallbacks(31);
  ASSERT_TRUE(owner.MarkSubmitted(31));
  ASSERT_TRUE(forward.applied());
  EXPECT_FALSE(owner.Observe(31, MakeTransactionOutput(6, 3, 3840, 2160, 144000)));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::FAILED);

  ASSERT_TRUE(owner.Begin(32, MakeTransactionOutput(6, 2, 4096, 2160, 60000),
                          MakeModeIntent(1, 3840, 2160, 144000)));
  const auto reverse = owner.MakeCallbacks(32);
  ASSERT_TRUE(owner.MarkSubmitted(32));
  ASSERT_TRUE(reverse.applied());
  EXPECT_TRUE(owner.Observe(32, MakeTransactionOutput(7, 1, 3840, 2160, 144000)));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::VERIFIED);
}

TEST(TestKWinManualModeTransaction, OnlyUnsubmittedPreparationCanBeCancelledLocally)
{
  KWinOutputTransactionCallbackOwner owner;
  const auto baseline = MakeTransactionOutput(5, 1, 3840, 2160, 144000);
  ASSERT_TRUE(owner.Begin(41, baseline, MakeModeIntent(2, 4096, 2160, 60000)));
  EXPECT_TRUE(owner.Cancel(41));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::CANCELLED);

  ASSERT_TRUE(owner.Begin(42, baseline, MakeModeIntent(2, 4096, 2160, 60000)));
  const auto callbacks = owner.MakeCallbacks(42);
  ASSERT_TRUE(owner.MarkSubmitted(42));
  EXPECT_TRUE(owner.Cancel(42));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::SUBMITTED);
  EXPECT_TRUE(owner.Superseded());
  EXPECT_FALSE(owner.Begin(43, baseline, MakeModeIntent(3, 3840, 2160, 120000)));

  EXPECT_TRUE(callbacks.applied());
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::ACKED);
  EXPECT_TRUE(owner.Observe(42, MakeTransactionOutput(6, 2, 4096, 2160, 60000)));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::VERIFIED);
}

TEST(TestKWinPhysicalDisplayAdaptation, SnapshotProjectsExactInventoryAndCurrentObservation)
{
  SharedSnapshotFixture fixture;
  ASSERT_EQ(fixture.observation.status, KWinOutputObservationStatus::CURRENT);
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  ASSERT_TRUE(snapshot->IsStructurallyValid());
  ASSERT_EQ(snapshot->inventory.modes.size(), 3u);

  const auto& association = snapshot->inventory.association;
  EXPECT_EQ(
      association.output.stablePhysicalIdentity,
      (std::optional{BackendScopedDisplayIdentity{"kwin-physical-display", "uuid-3:edid-3"}}));
  EXPECT_EQ(association.output.backendOutputIdentity,
            (BackendScopedDisplayIdentity{"kwin-wayland-output", "42"}));
  EXPECT_EQ(association.output.outputLifetime, 3u);
  EXPECT_EQ(association.presentationSurfaceIdentity,
            (BackendScopedDisplayIdentity{"wayland-presentation-surface", "7"}));
  EXPECT_EQ(snapshot->inventory.modes[1].nativeModeIdentity,
            (BackendScopedDisplayIdentity{"kwin-native-mode:3", "2"}));
  EXPECT_EQ(snapshot->inventory.modes[1].mode.refreshMilliHz, 23976);
  EXPECT_EQ(snapshot->inventory.modes[2].mode.refreshMilliHz, 24000);
  EXPECT_FALSE(snapshot->inventory.modes[0].mode.current);
  ASSERT_TRUE(snapshot->currentObservation);
  EXPECT_EQ(snapshot->currentObservation->currentNativeModeIdentity,
            (std::optional{BackendScopedDisplayIdentity{"kwin-native-mode:3", "1"}}));
  EXPECT_TRUE(snapshot->currentObservation->currentMode->current);
  EXPECT_TRUE(snapshot->HasFreshCurrentMode(std::chrono::steady_clock::now(),
                                            KWIN_MAX_PHYSICAL_OBSERVATION_AGE));
}

TEST(TestKWinPhysicalDisplayAdaptation, CurrentModeRefreshDoesNotReplaceSupportedInventory)
{
  SharedSnapshotFixture fixture;
  const auto original = fixture.Snapshot();
  ASSERT_TRUE(original);
  const auto originalCatalogue = original->inventory.catalogue;

  fixture.device.completedGeneration = 6;
  fixture.device.currentModeIdentity = 2;
  fixture.device.refreshMilliHz = 23976;
  fixture.device.completedAt = std::chrono::steady_clock::now();
  fixture.selection.refreshMilliHz = 23976;
  fixture.observation = fixture.resolver.Resolve(fixture.selection, {fixture.device});
  EXPECT_EQ(fixture.cataloguePublisher.Update(fixture.observation),
            KWinPhysicalModeCatalogueUpdate::UNCHANGED);

  const auto refreshed = fixture.Snapshot();
  ASSERT_TRUE(refreshed);
  EXPECT_EQ(refreshed->inventory.catalogue, originalCatalogue);
  EXPECT_EQ(refreshed->inventory.modes.size(), original->inventory.modes.size());
  EXPECT_FALSE(refreshed->inventory.modes[0].mode.current);
  EXPECT_EQ(refreshed->currentObservation->currentNativeModeIdentity,
            (std::optional{BackendScopedDisplayIdentity{"kwin-native-mode:3", "2"}}));
  EXPECT_EQ(refreshed->currentObservation->currentMode->refreshMilliHz, 23976);
  EXPECT_TRUE(refreshed->HasFreshCurrentMode(std::chrono::steady_clock::now(),
                                             KWIN_MAX_PHYSICAL_OBSERVATION_AGE));
}

TEST(TestKWinPhysicalDisplayAdaptation, SnapshotRejectsStaleOrMismatchedSourceGenerations)
{
  SharedSnapshotFixture fixture;
  ASSERT_TRUE(fixture.Snapshot());

  auto staleSelection = fixture.observation;
  ++staleSelection.selectedOutputGeneration;
  EXPECT_FALSE(BuildKWinPhysicalDisplaySnapshot(*fixture.cataloguePublisher.Get(), staleSelection,
                                                MakeAdaptationCapabilities(), 13));

  auto stalePublication = fixture.observation;
  ++stalePublication.publicationGeneration;
  EXPECT_FALSE(BuildKWinPhysicalDisplaySnapshot(*fixture.cataloguePublisher.Get(), stalePublication,
                                                MakeAdaptationCapabilities(), 13));

  auto staleDevice = fixture.observation;
  ++staleDevice.device->completedGeneration;
  EXPECT_FALSE(BuildKWinPhysicalDisplaySnapshot(*fixture.cataloguePublisher.Get(), staleDevice,
                                                MakeAdaptationCapabilities(), 13));

  auto unavailable = fixture.observation;
  unavailable.status = KWinOutputObservationStatus::UNAVAILABLE;
  EXPECT_FALSE(BuildKWinPhysicalDisplaySnapshot(*fixture.cataloguePublisher.Get(), unavailable,
                                                MakeAdaptationCapabilities(), 13));

  auto staleCatalogue = *fixture.cataloguePublisher.Get();
  ++staleCatalogue.selectedOutputGeneration;
  EXPECT_FALSE(BuildKWinPhysicalDisplaySnapshot(staleCatalogue, fixture.observation,
                                                MakeAdaptationCapabilities(), 13));
}

TEST(TestKWinPhysicalDisplayAdaptation, CompletedObservationMustMatchStablePhysicalIdentity)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  const auto completed =
      BuildKWinCompletedPhysicalObservation(snapshot->inventory.association, fixture.device);
  ASSERT_TRUE(completed);
  EXPECT_EQ(completed->currentNativeModeIdentity,
            (std::optional{BackendScopedDisplayIdentity{"kwin-native-mode:3", "1"}}));

  auto otherDevice = fixture.device;
  otherDevice.edidDigest = "different-edid";
  EXPECT_FALSE(BuildKWinCompletedPhysicalObservation(snapshot->inventory.association, otherDevice));
}

TEST(TestKWinPhysicalDisplayAdaptation, VerifiedReconcilerWitnessPreservesExactObservationFacts)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  auto witness = MakeTransactionOutput(9, 2, 4096, 2160, 60000);
  witness.identity.uuid = fixture.device.uuid;
  witness.identity.edidDigest = fixture.device.edidDigest;
  const auto observation =
      BuildKWinVerifiedPhysicalObservation(snapshot->inventory.association, witness);
  ASSERT_TRUE(observation);
  EXPECT_EQ(observation->identity.publisher,
            (BackendScopedDisplayIdentity{"kwin-output-device-done", "3"}));
  EXPECT_EQ(observation->identity.generation, witness.deviceGeneration);
  EXPECT_EQ(observation->currentMode->pixelExtent, (CSizeInt{4096, 2160}));
  EXPECT_EQ(observation->currentMode->refreshMilliHz, witness.refreshMilliHz);
  EXPECT_EQ(observation->currentNativeModeIdentity,
            std::optional{KWinNativeModeContractIdentity(3, witness.currentModeIdentity)});
  EXPECT_EQ(observation->observedAt, witness.observedAt);

  auto wrongOutput = snapshot->inventory.association;
  wrongOutput.output.outputLifetime++;
  EXPECT_FALSE(BuildKWinVerifiedPhysicalObservation(wrongOutput, witness));
  auto incomplete = witness;
  incomplete.observedAt = {};
  EXPECT_FALSE(BuildKWinVerifiedPhysicalObservation(snapshot->inventory.association, incomplete));
}

TEST(TestKWinPhysicalDisplayAdaptation, R70ColourObservationPreservesUnknownAndDisabled)
{
  SharedSnapshotFixture fixture;
  const auto initial = fixture.Snapshot();
  ASSERT_TRUE(initial && initial->currentObservation);
  const auto& colour = initial->currentObservation->colour;
  EXPECT_EQ(colour.hdrEnabled, std::optional{false});
  EXPECT_FALSE(colour.hdrSupported.has_value());
  EXPECT_FALSE(colour.wcgSupported.has_value());
  EXPECT_FALSE(colour.wcgEnabled.has_value());

  fixture.device.hdrSupported = true;
  fixture.device.wcgSupported = false;
  fixture.device.wcgEnabled = false;
  const auto completed = BuildKWinCompletedPhysicalObservation(
      initial->inventory.association, fixture.device);
  ASSERT_TRUE(completed);
  EXPECT_EQ(completed->colour.hdrSupported, std::optional{true});
  EXPECT_EQ(completed->colour.hdrEnabled, std::optional{false});
  EXPECT_EQ(completed->colour.wcgSupported, std::optional{false});
  EXPECT_EQ(completed->colour.wcgEnabled, std::optional{false});

  fixture.device.complete = false;
  EXPECT_FALSE(BuildKWinCompletedPhysicalObservation(initial->inventory.association,
                                                     fixture.device));
}

TEST(TestKWinPhysicalDisplayAdaptation, R70ColourChangeRefreshesObservationNotModeCatalogue)
{
  SharedSnapshotFixture fixture;
  const auto initial = fixture.Snapshot();
  ASSERT_TRUE(initial && initial->currentObservation);
  const auto initialGeneration = fixture.observation.publicationGeneration;
  fixture.device.completedGeneration++;
  fixture.device.hdrSupported = true;
  fixture.device.hdrEnabled = true;
  fixture.device.wcgSupported = true;
  fixture.device.wcgEnabled = false;
  fixture.device.completedAt = std::chrono::steady_clock::now();
  fixture.observation = fixture.resolver.Resolve(fixture.selection, {fixture.device});
  EXPECT_GT(fixture.observation.publicationGeneration, initialGeneration);
  EXPECT_EQ(fixture.cataloguePublisher.Update(fixture.observation),
            KWinPhysicalModeCatalogueUpdate::UNCHANGED);
  const auto next = fixture.Snapshot();
  ASSERT_TRUE(next && next->currentObservation);
  EXPECT_EQ(next->inventory.catalogue, initial->inventory.catalogue);
  const auto& colour = next->currentObservation->colour;
  EXPECT_EQ(colour.hdrSupported, std::optional{true});
  EXPECT_EQ(colour.hdrEnabled, std::optional{true});
  EXPECT_EQ(colour.wcgSupported, std::optional{true});
  EXPECT_EQ(colour.wcgEnabled, std::optional{false});
  EXPECT_FALSE(next->capabilities.nativeHdrSubmission);
  EXPECT_FALSE(next->capabilities.nativeWcgSubmission);
}

TEST(TestKWinPhysicalDisplayAdaptation, R70ColourFactsParticipateInObservationIdentity)
{
  SharedSnapshotFixture fixture;
  const auto before = fixture.observation.publicationGeneration;
  fixture.device.wcgEnabled = false;
  fixture.observation = fixture.resolver.Resolve(fixture.selection, {fixture.device});
  EXPECT_GT(fixture.observation.publicationGeneration, before);
  const auto known = fixture.observation.publicationGeneration;
  fixture.device.wcgEnabled.reset();
  fixture.observation = fixture.resolver.Resolve(fixture.selection, {fixture.device});
  EXPECT_GT(fixture.observation.publicationGeneration, known);
  fixture.device.complete = false;
  fixture.observation = fixture.resolver.Resolve(fixture.selection, {fixture.device});
  EXPECT_EQ(fixture.observation.status, KWinOutputObservationStatus::INCOMPLETE);
  EXPECT_FALSE(fixture.observation.device);
}

TEST(TestKWinPhysicalDisplayAdaptation, R70CachedVerificationCarriesObservedNotBaselineColour)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  KWinOutputTransactionCallbackOwner owner;
  auto baseline = MakeTransactionOutput(5, 1, 3840, 2160, 144000);
  baseline.identity = {fixture.device.uuid, fixture.device.edidDigest,
                       fixture.device.deviceLifetime};
  baseline.hdrSupported = true;
  baseline.wcgSupported = true;
  baseline.wcgEnabled = true;
  auto observed = MakeTransactionOutput(6, 2, 4096, 2160, 60000);
  observed.identity = baseline.identity;
  observed.hdrSupported = true;
  observed.wcgSupported = true;
  observed.wcgEnabled = false;
  ASSERT_TRUE(owner.Begin(18, baseline, MakeModeIntent(2, 4096, 2160, 60000)));
  ASSERT_TRUE(owner.MarkSubmitted(18));
  EXPECT_FALSE(owner.Observe(18, observed));
  ASSERT_TRUE(owner.MakeCallbacks(18).applied());
  ASSERT_EQ(owner.Phase(), KWinTransactionPhase::VERIFIED);
  const auto witness = owner.VerifiedObservation(18);
  ASSERT_TRUE(witness);
  const auto shared = BuildKWinVerifiedPhysicalObservation(snapshot->inventory.association,
                                                          *witness);
  ASSERT_TRUE(shared);
  EXPECT_EQ(shared->colour.hdrSupported, std::optional{true});
  EXPECT_EQ(shared->colour.hdrEnabled, std::optional{false});
  EXPECT_EQ(shared->colour.wcgSupported, std::optional{true});
  EXPECT_EQ(shared->colour.wcgEnabled, std::optional{false});
  EXPECT_EQ(shared->identity.generation, observed.deviceGeneration);
}

TEST(TestKWinPhysicalDisplayAdaptation, ManualAndInternalRequestsProjectToSameNativeBoundary)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  const auto& catalogue = *fixture.cataloguePublisher.Get();
  const auto manual = MakeManualRequest(catalogue, 21, catalogue.modes[1]);
  const DisplayModeRequestIdentity manualIdentity{13, manual.requestSequence};
  const auto manualIntent = BuildManualPhysicalModeIntent(
      manual, manualIdentity, std::chrono::steady_clock::now() + std::chrono::seconds{5}, catalogue,
      fixture.observation, *snapshot);
  ASSERT_TRUE(manualIntent);
  const auto fromManual =
      ProjectKWinIntentToNativeRequest(*manualIntent, *snapshot, catalogue, fixture.observation);
  ASSERT_TRUE(fromManual);
  EXPECT_EQ(*fromManual, manual);

  const DisplayModeRequestIdentity internalIdentity{91, 4};
  const auto internalIntent =
      MakePlaybackIntent(*snapshot, internalIdentity, snapshot->inventory.modes[1]);
  const auto fromInternal =
      ProjectKWinIntentToNativeRequest(internalIntent, *snapshot, catalogue, fixture.observation);
  ASSERT_TRUE(fromInternal);
  EXPECT_EQ(fromInternal->presentationSurfaceGeneration, fromManual->presentationSurfaceGeneration);
  EXPECT_EQ(fromInternal->waylandOutputGlobal, fromManual->waylandOutputGlobal);
  EXPECT_EQ(fromInternal->catalogueGeneration, fromManual->catalogueGeneration);
  EXPECT_EQ(fromInternal->deviceLifetime, fromManual->deviceLifetime);
  EXPECT_EQ(fromInternal->nativeModeIdentity, fromManual->nativeModeIdentity);
  EXPECT_EQ(fromInternal->width, fromManual->width);
  EXPECT_EQ(fromInternal->height, fromManual->height);
  EXPECT_EQ(fromInternal->refreshMilliHz, fromManual->refreshMilliHz);
  EXPECT_NE(fromInternal->requestSequence, fromManual->requestSequence);

  const KWinQualifiedPhysicalMode* manualTarget = nullptr;
  const KWinQualifiedPhysicalMode* internalTarget = nullptr;
  EXPECT_EQ(
      ValidateKWinManualModeRequest(*fromManual, true, catalogue, {fixture.device}, manualTarget),
      KWinManualModeRequestStatus::ACCEPT);
  EXPECT_EQ(ValidateKWinManualModeRequest(*fromInternal, true, catalogue, {fixture.device},
                                          internalTarget),
            KWinManualModeRequestStatus::ACCEPT);
  ASSERT_NE(manualTarget, nullptr);
  ASSERT_NE(internalTarget, nullptr);
  EXPECT_EQ(manualTarget->nativeModeIdentity, internalTarget->nativeModeIdentity);
  EXPECT_EQ(manualTarget->width, internalTarget->width);
  EXPECT_EQ(manualTarget->height, internalTarget->height);
  EXPECT_EQ(manualTarget->refreshMilliHz, internalTarget->refreshMilliHz);

  auto staleIntent = internalIntent;
  staleIntent.output.presentationSurfaceIdentity.value = "stale-surface";
  EXPECT_FALSE(
      ProjectKWinIntentToNativeRequest(staleIntent, *snapshot, catalogue, fixture.observation));
}

TEST(TestKWinPhysicalDisplayAdaptation, ManualBindingPreservesOriginDeadlineAndExactNativeMode)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  const auto& catalogue = *fixture.cataloguePublisher.Get();
  const auto request = MakeManualRequest(catalogue, 22, catalogue.modes[1]);
  const DisplayModeRequestIdentity identity{13, request.requestSequence};
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};

  CKWinPhysicalDisplayAdaptation adapter;
  adapter.PublishSnapshot(snapshot, MakeAvailability());
  ASSERT_EQ(adapter.PublishManual(request, identity, deadline), KWinIntentPublishResult::ACCEPTED);
  const auto exact = BuildManualPhysicalModeIntent(request, identity, deadline, catalogue,
                                                   fixture.observation, *snapshot);
  ASSERT_TRUE(exact);
  EXPECT_TRUE(adapter.SetPendingIntent(identity, *exact));
  const auto pending = adapter.Pending();
  ASSERT_TRUE(pending);
  EXPECT_TRUE(pending->manualIngress);
  EXPECT_EQ(pending->origin, DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL);
  EXPECT_TRUE(pending->IsValid());
  ASSERT_TRUE(pending->intent);
  EXPECT_EQ(pending->intent->origin, DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL);
  EXPECT_EQ(pending->deadline, deadline);
  EXPECT_EQ(pending->intent->target.nativeModeIdentity, exact->target.nativeModeIdentity);

  auto alteredTarget = *exact;
  alteredTarget.target = snapshot->inventory.modes[0];
  EXPECT_FALSE(adapter.SetPendingIntent(identity, alteredTarget));
  auto alteredDeadline = *exact;
  alteredDeadline.admissionDeadline += std::chrono::seconds{1};
  EXPECT_FALSE(adapter.SetPendingIntent(identity, alteredDeadline));
  auto wrongOrigin = *exact;
  wrongOrigin.origin = DisplayModeRequestOrigin::PLAYBACK_POLICY;
  wrongOrigin.purpose = DisplayModeRequestPurpose::PLAYBACK_ADAPTATION;
  wrongOrigin.session = PlaybackSessionIdentity{9};
  wrongOrigin.contentRevision = PlaybackContentRevision{4};
  wrongOrigin.policyRevision = DisplayAdaptationPolicyRevision{6};
  EXPECT_FALSE(adapter.SetPendingIntent(identity, wrongOrigin));
}

TEST(TestKWinPhysicalDisplayAdaptation, ConvertedManualRequestRetainsPriorityAcrossDeferredOwnerPass)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  const auto& catalogue = *fixture.cataloguePublisher.Get();
  const auto request = MakeManualRequest(catalogue, 23, catalogue.modes[1]);
  const DisplayModeRequestIdentity manualIdentity{13, request.requestSequence};
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};

  CKWinPhysicalDisplayAdaptation adapter;
  adapter.PublishSnapshot(snapshot, MakeAvailability());
  ASSERT_EQ(adapter.PublishManual(request, manualIdentity, deadline),
            KWinIntentPublishResult::ACCEPTED);
  const auto intent = BuildManualPhysicalModeIntent(request, manualIdentity, deadline, catalogue,
                                                     fixture.observation, *snapshot);
  ASSERT_TRUE(intent);
  ASSERT_TRUE(adapter.SetPendingIntent(manualIdentity, *intent));

  const DisplayModeRequestIdentity internalIdentity{90, 1};
  EXPECT_EQ(adapter.PublishIntent(MakePlaybackIntent(*snapshot, internalIdentity,
                                                     snapshot->inventory.modes[2])),
            KWinIntentPublishResult::LOWER_PRIORITY);
  ASSERT_TRUE(adapter.Pending());
  EXPECT_EQ(adapter.Pending()->origin, DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL);

  // Model the owner pass that cannot proceed until its exact presentation authority is available.
  const auto ownerPass = [&](bool presentationAuthorityReady)
  {
    if (!presentationAuthorityReady)
      return KWinPendingSubmissionResult::BUSY;
    return adapter.BeginNativePreparation(manualIdentity, std::chrono::steady_clock::now());
  };
  EXPECT_EQ(ownerPass(false), KWinPendingSubmissionResult::BUSY);
  EXPECT_EQ(adapter.Pending()->identity, manualIdentity);
  EXPECT_EQ(ownerPass(true), KWinPendingSubmissionResult::CLAIMED);
  const auto preparing = adapter.Pending();
  EXPECT_FALSE(preparing);
  EXPECT_EQ(adapter.RequestOrigin(manualIdentity),
            std::optional{DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL});

  const DisplayModeRequestIdentity internalDuringPreparation{90, 2};
  EXPECT_EQ(adapter.PublishIntent(MakePlaybackIntent(*snapshot, internalDuringPreparation,
                                                     snapshot->inventory.modes[2])),
            KWinIntentPublishResult::LOWER_PRIORITY);
  EXPECT_FALSE(adapter.Pending());
  EXPECT_EQ(adapter.CommitNativeSubmission(manualIdentity, std::chrono::steady_clock::now()),
            KWinPendingSubmissionResult::CLAIMED);

  const auto transaction = MakeSharedTransaction(manualIdentity, 14);
  PhysicalDisplayTransactionOutcome outcome;
  outcome.request = manualIdentity;
  outcome.origin = DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL;
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::PREPARED;
  outcome.transaction = transaction;
  outcome.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::SUBMITTED;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  EXPECT_EQ(adapter.Outcome(manualIdentity)->origin, DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL);
  EXPECT_TRUE(adapter.FinishNativeSubmission(manualIdentity));
}

TEST(TestKWinPhysicalDisplayAdaptation, PreSubmissionFailureWaitsForNativeConfigurationRelease)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  CKWinPhysicalDisplayAdaptation adapter;
  adapter.PublishSnapshot(snapshot, MakeAvailability());

  const DisplayModeRequestIdentity request{92, 1};
  ASSERT_EQ(
      adapter.PublishIntent(MakePlaybackIntent(*snapshot, request, snapshot->inventory.modes[1])),
      KWinIntentPublishResult::ACCEPTED);
  const auto transaction = MakeSharedTransaction(request, 31);
  PhysicalDisplayTransactionOutcome prepared;
  prepared.request = request;
  prepared.origin = DisplayModeRequestOrigin::PLAYBACK_POLICY;
  prepared.outcome = PhysicalDisplayTransactionOutcomeKind::PREPARED;
  prepared.transaction = transaction;
  prepared.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
  ASSERT_TRUE(adapter.PublishOutcome(prepared));

  auto prematureFailure = prepared;
  prematureFailure.outcome = PhysicalDisplayTransactionOutcomeKind::FAILED_BEFORE_SUBMISSION;
  EXPECT_FALSE(adapter.PublishOutcome(prematureFailure));
  const auto retained = adapter.Outcome(request);
  ASSERT_TRUE(retained);
  EXPECT_EQ(retained->outcome, PhysicalDisplayTransactionOutcomeKind::PREPARED);
  EXPECT_EQ(retained->nativeConfiguration, NativeConfigurationReleaseState::OWNED);

  auto releasedFailure = prematureFailure;
  releasedFailure.nativeConfiguration = NativeConfigurationReleaseState::RELEASED;
  ASSERT_TRUE(adapter.PublishOutcome(releasedFailure));
  const auto terminal = adapter.Outcome(request);
  ASSERT_TRUE(terminal);
  EXPECT_EQ(terminal->outcome, PhysicalDisplayTransactionOutcomeKind::FAILED_BEFORE_SUBMISSION);
  EXPECT_EQ(terminal->nativeConfiguration, NativeConfigurationReleaseState::RELEASED);
  EXPECT_TRUE(terminal->CanStartAnotherNativeTransaction());
}

TEST(TestKWinPhysicalDisplayAdaptation, RequestArbitrationPrioritisesManualAndBoundsPendingState)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  CKWinPhysicalDisplayAdaptation adapter;
  adapter.PublishSnapshot(snapshot, MakeAvailability());

  const DisplayModeRequestIdentity internalOne{90, 1};
  const DisplayModeRequestIdentity internalTwo{90, 2};
  auto first = MakePlaybackIntent(*snapshot, internalOne, snapshot->inventory.modes[1]);
  ASSERT_EQ(adapter.PublishIntent(first), KWinIntentPublishResult::ACCEPTED);

  const auto manual = MakeManualRequest(*fixture.cataloguePublisher.Get(), 8,
                                        fixture.cataloguePublisher.Get()->modes[1]);
  const DisplayModeRequestIdentity manualIdentity{13, 8};
  const auto manualResult = adapter.PublishManual(
      manual, manualIdentity, std::chrono::steady_clock::now() + std::chrono::seconds{5});
  EXPECT_EQ(manualResult, KWinIntentPublishResult::SUPERSEDED_PENDING);
  ASSERT_TRUE(adapter.Pending());
  EXPECT_EQ(adapter.Pending()->identity, manualIdentity);
  ASSERT_TRUE(adapter.Outcome(internalOne));
  EXPECT_EQ(adapter.Outcome(internalOne)->outcome,
            PhysicalDisplayTransactionOutcomeKind::SUPERSEDED_BEFORE_SUBMISSION);

  auto second = MakePlaybackIntent(*snapshot, internalTwo, snapshot->inventory.modes[1]);
  EXPECT_EQ(adapter.PublishIntent(second), KWinIntentPublishResult::LOWER_PRIORITY);
  EXPECT_EQ(adapter.Pending()->identity, manualIdentity);
}

TEST(TestKWinPhysicalDisplayAdaptation,
     PlaybackContextAndPolicyRevocationLinearizeBeforeNativeSubmission)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);

  const auto stage = [&](CKWinPhysicalDisplayAdaptation& adapter,
                         const DisplayModeRequestIdentity& identity)
  {
    adapter.PublishSnapshot(snapshot, MakeAvailability());
    adapter.PublishPlaybackAuthorization({{9}, {4}, false, false, std::nullopt});
    adapter.PublishPlaybackPolicyRevision(DisplayAdaptationPolicyRevision{6});
    ASSERT_EQ(adapter.PublishIntent(
                  MakePlaybackIntent(*snapshot, identity, snapshot->inventory.modes[1])),
              KWinIntentPublishResult::ACCEPTED);
    ASSERT_EQ(adapter.BeginNativePreparation(identity, std::chrono::steady_clock::now()),
              KWinPendingSubmissionResult::CLAIMED);
  };

  CKWinPhysicalDisplayAdaptation contentRevoked;
  const DisplayModeRequestIdentity contentIdentity{90, 31};
  stage(contentRevoked, contentIdentity);
  contentRevoked.PublishPlaybackAuthorization({{9}, {5}, false, false, std::nullopt});
  EXPECT_EQ(contentRevoked.CommitNativeSubmission(contentIdentity, std::chrono::steady_clock::now()),
            KWinPendingSubmissionResult::SUPERSEDED);
  EXPECT_TRUE(contentRevoked.FinishNativeSubmission(contentIdentity));

  CKWinPhysicalDisplayAdaptation boundaryRevoked;
  const DisplayModeRequestIdentity boundaryIdentity{90, 32};
  stage(boundaryRevoked, boundaryIdentity);
  boundaryRevoked.PublishPlaybackAuthorization({{9}, {4}, true, false, std::nullopt});
  EXPECT_EQ(boundaryRevoked.CommitNativeSubmission(boundaryIdentity,
                                                    std::chrono::steady_clock::now()),
            KWinPendingSubmissionResult::SUPERSEDED);
  EXPECT_TRUE(boundaryRevoked.FinishNativeSubmission(boundaryIdentity));

  CKWinPhysicalDisplayAdaptation policyRevoked;
  const DisplayModeRequestIdentity policyIdentity{90, 33};
  stage(policyRevoked, policyIdentity);
  policyRevoked.PublishPlaybackPolicyRevision(DisplayAdaptationPolicyRevision{7});
  EXPECT_EQ(policyRevoked.CommitNativeSubmission(policyIdentity, std::chrono::steady_clock::now()),
            KWinPendingSubmissionResult::SUPERSEDED);
  EXPECT_TRUE(policyRevoked.FinishNativeSubmission(policyIdentity));

  CKWinPhysicalDisplayAdaptation claimed;
  const DisplayModeRequestIdentity claimedIdentity{90, 34};
  stage(claimed, claimedIdentity);
  ASSERT_EQ(claimed.CommitNativeSubmission(claimedIdentity, std::chrono::steady_clock::now()),
            KWinPendingSubmissionResult::CLAIMED);
  claimed.PublishPlaybackAuthorization({{9}, {5}, true, false, std::nullopt});
  EXPECT_EQ(claimed.WithdrawIntent(claimedIdentity),
            KODI::WINDOWING::PhysicalDisplayIntentWithdrawalResult::ALREADY_SUBMITTED);
  EXPECT_TRUE(claimed.FinishNativeSubmission(claimedIdentity));
}

TEST(TestKWinPhysicalDisplayAdaptation, NewIntentDuringPreparationCancelsOnlyBeforeSubmission)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  CKWinPhysicalDisplayAdaptation adapter;
  adapter.PublishSnapshot(snapshot, MakeAvailability());
  adapter.PublishPlaybackAuthorization({{9}, {4}, false, false, std::nullopt});
  adapter.PublishPlaybackPolicyRevision(DisplayAdaptationPolicyRevision{6});

  const DisplayModeRequestIdentity firstIdentity{90, 11};
  const DisplayModeRequestIdentity nextIdentity{90, 12};
  ASSERT_EQ(adapter.PublishIntent(
                MakePlaybackIntent(*snapshot, firstIdentity, snapshot->inventory.modes[1])),
            KWinIntentPublishResult::ACCEPTED);
  ASSERT_EQ(adapter.BeginNativePreparation(firstIdentity, std::chrono::steady_clock::now()),
            KWinPendingSubmissionResult::CLAIMED);

  ASSERT_EQ(adapter.PublishIntent(
                MakePlaybackIntent(*snapshot, nextIdentity, snapshot->inventory.modes[2])),
            KWinIntentPublishResult::ACCEPTED);
  EXPECT_EQ(adapter.CommitNativeSubmission(firstIdentity, std::chrono::steady_clock::now()),
            KWinPendingSubmissionResult::SUPERSEDED);
  EXPECT_EQ(
      adapter.ClassifyUnsubmitted(firstIdentity, std::chrono::steady_clock::now(),
                                  PhysicalDisplayTransactionOutcomeKind::FAILED_BEFORE_SUBMISSION),
      PhysicalDisplayTransactionOutcomeKind::SUPERSEDED_BEFORE_SUBMISSION);
  EXPECT_TRUE(adapter.FinishNativeSubmission(firstIdentity));
  EXPECT_EQ(adapter.Pending()->identity, nextIdentity);
}

TEST(TestKWinPhysicalDisplayAdaptation, SubmittedRequestSurvivesNewerPendingIntent)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  CKWinPhysicalDisplayAdaptation adapter;
  adapter.PublishSnapshot(snapshot, MakeAvailability());
  adapter.PublishPlaybackAuthorization({{9}, {4}, false, false, std::nullopt});
  adapter.PublishPlaybackPolicyRevision(DisplayAdaptationPolicyRevision{6});

  const DisplayModeRequestIdentity request{90, 21};
  const DisplayModeRequestIdentity nextRequest{90, 22};
  ASSERT_EQ(
      adapter.PublishIntent(MakePlaybackIntent(*snapshot, request, snapshot->inventory.modes[1])),
      KWinIntentPublishResult::ACCEPTED);
  ASSERT_EQ(adapter.BeginNativePreparation(request, std::chrono::steady_clock::now()),
            KWinPendingSubmissionResult::CLAIMED);
  ASSERT_EQ(adapter.CommitNativeSubmission(request, std::chrono::steady_clock::now()),
            KWinPendingSubmissionResult::CLAIMED);

  const auto transaction = MakeSharedTransaction(request, 5);
  PhysicalDisplayTransactionOutcome prepared;
  prepared.request = request;
  prepared.outcome = PhysicalDisplayTransactionOutcomeKind::PREPARED;
  prepared.transaction = transaction;
  prepared.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
  ASSERT_TRUE(adapter.PublishOutcome(prepared));
  prepared.outcome = PhysicalDisplayTransactionOutcomeKind::SUBMITTED;
  ASSERT_TRUE(adapter.PublishOutcome(prepared));
  ASSERT_TRUE(adapter.FinishNativeSubmission(request));

  ASSERT_EQ(adapter.PublishIntent(
                MakePlaybackIntent(*snapshot, nextRequest, snapshot->inventory.modes[2])),
            KWinIntentPublishResult::ACCEPTED);
  ASSERT_TRUE(adapter.Outcome(request));
  EXPECT_EQ(adapter.Outcome(request)->outcome, PhysicalDisplayTransactionOutcomeKind::SUBMITTED);
  EXPECT_EQ(adapter.Outcome(request)->transaction, std::optional{transaction});
  EXPECT_FALSE(adapter.Outcome(request)->CanStartAnotherNativeTransaction());
  EXPECT_EQ(adapter.Pending()->identity, nextRequest);
}

TEST(TestKWinPhysicalDisplayAdaptation, VerificationAndNativeReleaseRemainSeparate)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  CKWinPhysicalDisplayAdaptation adapter;
  adapter.PublishSnapshot(snapshot, MakeAvailability());

  const DisplayModeRequestIdentity request{90, 31};
  ASSERT_EQ(
      adapter.PublishIntent(MakePlaybackIntent(*snapshot, request, snapshot->inventory.modes[0])),
      KWinIntentPublishResult::ACCEPTED);
  const auto transaction = MakeSharedTransaction(request, 7);

  PhysicalDisplayTransactionOutcome outcome;
  outcome.request = request;
  outcome.transaction = transaction;
  outcome.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::SUBMITTED;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::ACKNOWLEDGED;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::PHYSICALLY_VERIFIED;
  outcome.verifiedPhysicalState = *snapshot->currentObservation;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));

  auto observed = adapter.Outcome(request);
  ASSERT_TRUE(observed);
  EXPECT_TRUE(observed->IsPhysicallyVerified());
  EXPECT_TRUE(observed->HasOutstandingNativeConfiguration());
  EXPECT_FALSE(observed->CanStartAnotherNativeTransaction());
  EXPECT_FALSE(adapter.ConsumeTerminalOutcome(request));

  outcome.nativeConfiguration = NativeConfigurationReleaseState::RELEASED;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  observed = adapter.Outcome(request);
  ASSERT_TRUE(observed);
  EXPECT_TRUE(observed->CanStartAnotherNativeTransaction());
  EXPECT_EQ(observed->nativeConfiguration, NativeConfigurationReleaseState::RELEASED);
  const auto consumed = adapter.ConsumeTerminalOutcome(request);
  ASSERT_TRUE(consumed);
  EXPECT_EQ(consumed->outcome, PhysicalDisplayTransactionOutcomeKind::PHYSICALLY_VERIFIED);
  EXPECT_EQ(consumed->nativeConfiguration, NativeConfigurationReleaseState::RELEASED);
}

TEST(TestKWinPhysicalDisplayAdaptation, UncertainSubmissionIsRetainedUntilExactResolution)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  CKWinPhysicalDisplayAdaptation adapter;
  adapter.PublishSnapshot(snapshot, MakeAvailability());

  const DisplayModeRequestIdentity request{90, 41};
  ASSERT_EQ(
      adapter.PublishIntent(MakePlaybackIntent(*snapshot, request, snapshot->inventory.modes[0])),
      KWinIntentPublishResult::ACCEPTED);
  const auto transaction = MakeSharedTransaction(request, 8);
  PhysicalDisplayTransactionOutcome outcome;
  outcome.request = request;
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::UNRESOLVED_AFTER_SUBMISSION;
  outcome.transaction = transaction;
  outcome.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  EXPECT_FALSE(adapter.ConsumeTerminalOutcome(request));

  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::FAILED_AFTER_SUBMISSION_RESOLVED;
  outcome.resolutionEvidence = PhysicalDisplayResolutionEvidence{
      PhysicalDisplayResolutionEvidenceKind::NATIVE_FAILURE_CALLBACK, transaction, std::nullopt};
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  EXPECT_FALSE(adapter.Outcome(request)->CanStartAnotherNativeTransaction());
  EXPECT_FALSE(adapter.ConsumeTerminalOutcome(request));
  outcome.nativeConfiguration = NativeConfigurationReleaseState::RELEASED;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  EXPECT_TRUE(adapter.Outcome(request)->CanStartAnotherNativeTransaction());
  const auto consumed = adapter.ConsumeTerminalOutcome(request);
  ASSERT_TRUE(consumed);
  EXPECT_EQ(consumed->outcome,
            PhysicalDisplayTransactionOutcomeKind::FAILED_AFTER_SUBMISSION_RESOLVED);
}

TEST(TestKWinPhysicalDisplayAdaptation, ManualTerminalOutcomesRetireWithinBoundedCapacity)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  const auto& catalogue = *fixture.cataloguePublisher.Get();
  CKWinPhysicalDisplayAdaptation adapter;
  adapter.PublishSnapshot(snapshot, MakeAvailability());

  for (std::uint64_t sequence = 1; sequence <= 40; ++sequence)
  {
    const auto request = MakeManualRequest(catalogue, sequence, catalogue.modes[1]);
    const DisplayModeRequestIdentity identity{13, sequence};
    ASSERT_EQ(adapter.PublishManual(request, identity,
                                    std::chrono::steady_clock::now() + std::chrono::seconds{5}),
              KWinIntentPublishResult::ACCEPTED);
    auto outcome = adapter.Outcome(identity);
    ASSERT_TRUE(outcome);
    outcome->outcome = PhysicalDisplayTransactionOutcomeKind::FAILED_BEFORE_SUBMISSION;
    outcome->origin = DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL;
    ASSERT_TRUE(adapter.PublishOutcome(*outcome));
    ASSERT_TRUE(adapter.ClearPending(identity));
  }

  EXPECT_EQ(CKWinPhysicalDisplayAdaptation::MAX_RETAINED_OUTCOMES, 32u);
  EXPECT_FALSE(adapter.Outcome(DisplayModeRequestIdentity{13, 1}));
  EXPECT_FALSE(adapter.Outcome(DisplayModeRequestIdentity{13, 8}));
  EXPECT_TRUE(adapter.Outcome(DisplayModeRequestIdentity{13, 9}));
  EXPECT_TRUE(adapter.Outcome(DisplayModeRequestIdentity{13, 40}));
}

TEST(TestKWinPhysicalDisplayAdaptation, CapacityPressureNeverEvictsOwnedNativeObligations)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  const auto& catalogue = *fixture.cataloguePublisher.Get();
  CKWinPhysicalDisplayAdaptation adapter;
  adapter.PublishSnapshot(snapshot, MakeAvailability());

  for (std::uint64_t sequence = 1; sequence <= 32; ++sequence)
  {
    const DisplayModeRequestIdentity request{300, sequence};
    PhysicalDisplayTransactionOutcome outcome;
    outcome.request = request;
    outcome.transaction = MakeSharedTransaction(request, sequence);
    outcome.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
    if (sequence <= 8)
      outcome.outcome = PhysicalDisplayTransactionOutcomeKind::PREPARED;
    else if (sequence <= 16)
      outcome.outcome = PhysicalDisplayTransactionOutcomeKind::UNRESOLVED_AFTER_SUBMISSION;
    else if (sequence <= 24)
    {
      outcome.outcome = PhysicalDisplayTransactionOutcomeKind::PHYSICALLY_VERIFIED;
      outcome.verifiedPhysicalState = *snapshot->currentObservation;
    }
    else
    {
      outcome.outcome = PhysicalDisplayTransactionOutcomeKind::FAILED_AFTER_SUBMISSION_RESOLVED;
      outcome.resolutionEvidence = PhysicalDisplayResolutionEvidence{
          PhysicalDisplayResolutionEvidenceKind::NATIVE_FAILURE_CALLBACK,
          *outcome.transaction, std::nullopt};
    }
    ASSERT_TRUE(adapter.PublishOutcome(outcome));
  }

  const auto manual = MakeManualRequest(catalogue, 1, catalogue.modes[1]);
  EXPECT_EQ(adapter.PublishManual(manual, DisplayModeRequestIdentity{13, 1},
                                  std::chrono::steady_clock::now() + std::chrono::seconds{5}),
            KWinIntentPublishResult::RESULT_CAPACITY);
  for (std::uint64_t sequence = 1; sequence <= 32; ++sequence)
  {
    const auto retained = adapter.Outcome(DisplayModeRequestIdentity{300, sequence});
    ASSERT_TRUE(retained);
    EXPECT_EQ(retained->nativeConfiguration, NativeConfigurationReleaseState::OWNED);
  }
}

TEST(TestKWinPhysicalDisplayAdaptation, RequestIdentityAndTransactionIdentityRemainImmutable)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  const auto& catalogue = *fixture.cataloguePublisher.Get();
  CKWinPhysicalDisplayAdaptation adapter;
  adapter.PublishSnapshot(snapshot, MakeAvailability());

  const DisplayModeRequestIdentity request{90, 71};
  ASSERT_EQ(adapter.PublishIntent(
                MakePlaybackIntent(*snapshot, request, snapshot->inventory.modes[1])),
            KWinIntentPublishResult::ACCEPTED);
  const auto transaction = MakeSharedTransaction(request, 11);
  PhysicalDisplayTransactionOutcome outcome;
  outcome.request = request;
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::SUBMITTED;
  outcome.transaction = transaction;
  outcome.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::UNRESOLVED_AFTER_SUBMISSION;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));

  auto changedTransaction = outcome;
  changedTransaction.transaction = MakeSharedTransaction(request, 12);
  EXPECT_FALSE(adapter.PublishOutcome(changedTransaction));
  auto changedOrigin = outcome;
  changedOrigin.origin = DisplayModeRequestOrigin::PLAYBACK_SESSION_RESTORATION;
  EXPECT_FALSE(adapter.PublishOutcome(changedOrigin));

  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::FAILED_AFTER_SUBMISSION_RESOLVED;
  outcome.resolutionEvidence = PhysicalDisplayResolutionEvidence{
      PhysicalDisplayResolutionEvidenceKind::NATIVE_FAILURE_CALLBACK, transaction, std::nullopt};
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  outcome.nativeConfiguration = NativeConfigurationReleaseState::RELEASED;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  ASSERT_TRUE(adapter.ConsumeTerminalOutcome(request));

  EXPECT_EQ(adapter.PublishIntent(
                MakePlaybackIntent(*snapshot, request, snapshot->inventory.modes[2])),
            KWinIntentPublishResult::NON_MONOTONIC_IDENTITY);
  const auto collidingManual = MakeManualRequest(catalogue, request.sequence + 1,
                                                 catalogue.modes[1]);
  EXPECT_EQ(adapter.PublishManual(collidingManual,
                                  DisplayModeRequestIdentity{request.issuerLifetime,
                                                             request.sequence + 1},
                                  std::chrono::steady_clock::now() + std::chrono::seconds{5}),
            KWinIntentPublishResult::IDENTITY_ORIGIN_COLLISION);
}

namespace
{
struct R70TestNativeProxy
{
  bool valid{true};
  explicit operator bool() const { return valid; }
};

struct R70TestNativeConfiguration
{
  bool hdrAvailable{true};
  bool wcgAvailable{true};
  std::string failAt;
  std::vector<std::string> events;
  explicit operator bool() const { return true; }
  bool can_set_high_dynamic_range() const { return hdrAvailable; }
  bool can_set_wide_color_gamut() const { return wcgAvailable; }
  void Record(std::string event)
  {
    events.push_back(event);
    if (event == failAt)
      throw std::runtime_error("injected marshalling failure");
  }
  void mode(const R70TestNativeProxy&, const R70TestNativeProxy&) { Record("mode"); }
  void set_high_dynamic_range(const R70TestNativeProxy&, unsigned value)
  {
    Record(value ? "hdr-on" : "hdr-off");
  }
  void set_wide_color_gamut(const R70TestNativeProxy&, unsigned value)
  {
    Record(value ? "wcg-on" : "wcg-off");
  }
  void apply() { Record("apply"); }
};

struct R70NativeSubmissionFixture
{
  R70TestNativeConfiguration configuration;
  R70TestNativeProxy device;
  R70TestNativeProxy mode;
  bool applyIssued{};
  bool admission{true};
  KWinNativeSubmitResult Submit(const KWinTransactionIntent& intent,
                               const R70TestNativeProxy* nativeMode)
  {
    return SubmitKWinPreparedConfiguration(
        configuration, device, nativeMode, intent, applyIssued,
        [&] { configuration.Record("submitted"); return admission; },
        [&] { configuration.Record("cancel"); });
  }
};

KWinTransactionOutput R70ColourBaseline()
{
  auto baseline = MakeTransactionOutput(5, 1, 3840, 2160, 144000);
  baseline.hdrSupported = true;
  baseline.wcgSupported = true;
  baseline.wcgEnabled = false;
  return baseline;
}
} // namespace

TEST(TestKWinManualModeTransaction, R70NativeHdrOnlyDoesNotMarshalMode)
{
  R70NativeSubmissionFixture f;
  KWinTransactionIntent intent;
  intent.changeHdr = true;
  intent.hdr = true;
  EXPECT_EQ(f.Submit(intent, nullptr), KWinNativeSubmitResult::SUBMITTED);
  EXPECT_EQ(f.configuration.events, (std::vector<std::string>{"hdr-on", "submitted", "apply"}));
  EXPECT_TRUE(f.applyIssued);
  EXPECT_EQ(f.Submit(intent, nullptr), KWinNativeSubmitResult::REJECTED);
  EXPECT_EQ(f.configuration.events.size(), 3u);
}

TEST(TestKWinManualModeTransaction, R70NativeCombinedPropertiesUseOneApply)
{
  R70NativeSubmissionFixture f;
  auto intent = MakeModeIntent(2, 3840, 2160, 120000);
  intent.changeHdr = true;
  intent.hdr = false;
  intent.targetWcg = false;
  EXPECT_EQ(f.Submit(intent, &f.mode), KWinNativeSubmitResult::SUBMITTED);
  EXPECT_EQ(f.configuration.events,
            (std::vector<std::string>{"mode", "hdr-off", "wcg-off", "submitted", "apply"}));
}

TEST(TestKWinManualModeTransaction, R70NativePreflightRejectsBeforeAnyMarshalling)
{
  R70NativeSubmissionFixture f;
  auto intent = MakeModeIntent(2, 3840, 2160, 120000);
  intent.changeHdr = true;
  intent.hdr = true;
  intent.targetWcg = true;
  f.configuration.wcgAvailable = false;
  EXPECT_EQ(f.Submit(intent, &f.mode), KWinNativeSubmitResult::REJECTED);
  f.configuration.wcgAvailable = true;
  f.configuration.hdrAvailable = false;
  EXPECT_EQ(f.Submit(intent, &f.mode), KWinNativeSubmitResult::REJECTED);
  f.configuration.hdrAvailable = true;
  EXPECT_EQ(f.Submit(intent, nullptr), KWinNativeSubmitResult::REJECTED);
  EXPECT_TRUE(f.configuration.events.empty());
  EXPECT_FALSE(f.applyIssued);
}

TEST(TestKWinManualModeTransaction, R70NativePartialPropertyFailureNeverApplies)
{
  R70NativeSubmissionFixture f;
  auto intent = MakeModeIntent(2, 3840, 2160, 120000);
  intent.changeHdr = true;
  intent.hdr = true;
  f.configuration.failAt = "hdr-on";
  EXPECT_EQ(f.Submit(intent, &f.mode), KWinNativeSubmitResult::REJECTED);
  EXPECT_EQ(f.configuration.events, (std::vector<std::string>{"mode", "hdr-on", "cancel"}));
  EXPECT_FALSE(f.applyIssued);
}

TEST(TestKWinManualModeTransaction, R70NativeAdmissionFailureAndUncertainApplyAreDistinct)
{
  KWinTransactionIntent intent;
  intent.targetWcg = true;
  R70NativeSubmissionFixture rejected;
  rejected.admission = false;
  EXPECT_EQ(rejected.Submit(intent, nullptr), KWinNativeSubmitResult::REJECTED);
  EXPECT_EQ(rejected.configuration.events,
            (std::vector<std::string>{"wcg-on", "submitted", "cancel"}));
  EXPECT_FALSE(rejected.applyIssued);
  R70NativeSubmissionFixture uncertain;
  uncertain.configuration.failAt = "apply";
  EXPECT_EQ(uncertain.Submit(intent, nullptr), KWinNativeSubmitResult::UNCERTAIN);
  EXPECT_TRUE(uncertain.applyIssued);
  EXPECT_EQ(uncertain.Submit(intent, nullptr), KWinNativeSubmitResult::REJECTED);
  EXPECT_EQ(uncertain.configuration.events,
            (std::vector<std::string>{"wcg-on", "submitted", "apply"}));
}

TEST(TestKWinManualModeTransaction, R70NativeModeOnlyDoesNotRequireColourOperations)
{
  R70NativeSubmissionFixture f;
  f.configuration.hdrAvailable = false;
  f.configuration.wcgAvailable = false;
  EXPECT_EQ(f.Submit(MakeModeIntent(2, 3840, 2160, 120000), &f.mode),
            KWinNativeSubmitResult::SUBMITTED);
  EXPECT_EQ(f.configuration.events, (std::vector<std::string>{"mode", "submitted", "apply"}));
}

TEST(TestKWinManualModeTransaction, R70ColourTransactionNeedsQualifiedRestorableBaseline)
{
  KWinOutputTransactionCallbackOwner owner;
  auto baseline = R70ColourBaseline();
  KWinTransactionIntent intent;
  intent.changeHdr = true;
  intent.hdr = true;
  baseline.wcgEnabled.reset();
  EXPECT_FALSE(owner.Begin(50, baseline, intent));
  baseline.wcgEnabled = false;
  baseline.hdrSupported.reset();
  EXPECT_FALSE(owner.Begin(50, baseline, intent));
  baseline.hdrSupported = true;
  baseline.currentModeIdentity = 0;
  EXPECT_FALSE(owner.Begin(50, baseline, intent));
  baseline.currentModeIdentity = 1;
  EXPECT_TRUE(owner.Begin(50, baseline, intent));
}

TEST(TestKWinManualModeTransaction, R70HdrOnlyVerificationPreservesModeAndWcg)
{
  KWinOutputTransactionCallbackOwner owner;
  const auto baseline = R70ColourBaseline();
  KWinTransactionIntent intent;
  intent.changeHdr = true;
  intent.hdr = true;
  ASSERT_TRUE(owner.Begin(51, baseline, intent));
  ASSERT_TRUE(owner.MarkSubmitted(51));
  auto observed = baseline;
  observed.deviceGeneration = observed.publicationGeneration = 6;
  observed.hdr = true;
  observed.wcgEnabled = true;
  EXPECT_FALSE(owner.Observe(51, observed));
  ASSERT_TRUE(owner.MakeCallbacks(51).applied());
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::ACKED);
  observed.deviceGeneration = observed.publicationGeneration = 7;
  observed.wcgEnabled.reset();
  EXPECT_FALSE(owner.Observe(51, observed));
  observed.deviceGeneration = observed.publicationGeneration = 8;
  observed.wcgEnabled = false;
  observed.currentModeIdentity = 2;
  EXPECT_FALSE(owner.Observe(51, observed));
  observed.deviceGeneration = observed.publicationGeneration = 9;
  observed.currentModeIdentity = 1;
  EXPECT_TRUE(owner.Observe(51, observed));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::VERIFIED);
  ASSERT_TRUE(owner.VerifiedObservation(51));
  EXPECT_EQ(owner.VerifiedObservation(51)->wcgEnabled, std::optional{false});
}

TEST(TestKWinManualModeTransaction, R70CombinedVerificationRequiresAllRequestedProperties)
{
  KWinOutputTransactionCallbackOwner owner;
  auto baseline = R70ColourBaseline();
  auto intent = MakeModeIntent(2, 3840, 2160, 120000);
  intent.changeHdr = true;
  intent.hdr = true;
  intent.targetWcg = true;
  ASSERT_TRUE(owner.Begin(52, baseline, intent));
  ASSERT_TRUE(owner.MarkSubmitted(52));
  auto observed = baseline;
  observed.deviceGeneration = observed.publicationGeneration = 6;
  observed.currentModeIdentity = 2;
  observed.refreshMilliHz = 120000;
  observed.hdr = true;
  EXPECT_FALSE(owner.Observe(52, observed));
  ASSERT_TRUE(owner.MakeCallbacks(52).applied());
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::ACKED);
  observed.deviceGeneration = observed.publicationGeneration = 7;
  observed.wcgEnabled = true;
  EXPECT_TRUE(owner.Observe(52, observed));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::VERIFIED);
}

TEST(TestKWinManualModeTransaction, R70ColourAwareModeOnlyPreservesWcg)
{
  KWinOutputTransactionCallbackOwner owner;
  auto baseline = R70ColourBaseline();
  auto intent = MakeModeIntent(2, 3840, 2160, 120000);
  intent.requireColourWitness = true;
  ASSERT_TRUE(owner.Begin(53, baseline, intent));
  ASSERT_TRUE(owner.MarkSubmitted(53));
  auto observed = baseline;
  observed.deviceGeneration = observed.publicationGeneration = 6;
  observed.currentModeIdentity = 2;
  observed.refreshMilliHz = 120000;
  observed.wcgEnabled = true;
  EXPECT_FALSE(owner.Observe(53, observed));
  ASSERT_TRUE(owner.MakeCallbacks(53).applied());
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::ACKED);
  observed.deviceGeneration = observed.publicationGeneration = 7;
  observed.wcgEnabled = false;
  EXPECT_TRUE(owner.Observe(53, observed));
}

namespace
{
struct R70NativeRequestFixture
{
  KWinSelectedOutputObservation observation;
  KWinQualifiedPhysicalModeCatalogue catalogue;
  KWinOutputRequest request;
  KWinNativeDeviceView native;

  R70NativeRequestFixture()
  {
    auto device = MakeDevice("HDMI-A-1", 3, 5);
    device.replicationSourceKnown = true;
    device.hdrSupported = true;
    device.wcgSupported = true;
    device.wcgEnabled = false;
    CKWinOutputObservationResolver resolver;
    observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {device});
    catalogue = *BuildKWinQualifiedPhysicalModeCatalogue(observation);
    catalogue.catalogueGeneration = 9;
    request.expectedUuid = device.uuid;
    request.expectedEdidDigest = device.edidDigest;
    request.expectedDeviceLifetime = device.deviceLifetime;
    request.expectedDeviceGeneration = device.completedGeneration;
    request.expectedPublicationGeneration = observation.publicationGeneration;
    request.expectedSelectedGeneration = observation.selectedOutputGeneration;
    request.expectedPresentationSurfaceGeneration = observation.presentationSurfaceGeneration;
    request.expectedWaylandOutputGlobal = observation.waylandOutputGlobal;
    request.expectedCatalogueGeneration = catalogue.catalogueGeneration;
    request.changeHdr = true;
    request.targetHdr = true;
    native.published = device;
    native.proxyValid = true;
    native.publishedComplete = true;
    for (const auto& mode : device.availableModes)
      native.modes.push_back({{mode.width, mode.height, mode.refreshMilliHz},
                              true, false, true, true, mode.nativeModeIdentity});
  }

  KWinOutputRequestResult Resolve(bool hdrControl = true, bool wcgControl = true) const
  {
    return ResolveKWinObservedRequest(observation, catalogue, request, hdrControl, false,
                                      wcgControl);
  }

  KWinNativeValidation Validate(const KWinOutputRequestResult& proposal) const
  {
    return ValidateKWinNativeView(observation, request, proposal, native);
  }
};
} // namespace

TEST(TestKWinPhysicalModeCatalogue, R70HdrOnlyQualifiesExactRetainedNativeMode)
{
  R70NativeRequestFixture f;
  const auto proposal = f.Resolve();
  ASSERT_EQ(proposal.decision, KWinOutputRequestDecision::PROPOSED);
  EXPECT_FALSE(proposal.changeMode);
  EXPECT_TRUE(proposal.changeHdr);
  EXPECT_TRUE(proposal.requireColourWitness);
  EXPECT_EQ(proposal.mode.nativeModeIdentity, 1u);
  EXPECT_EQ(f.Validate(proposal), KWinNativeValidation::ACCEPT);
  auto forged = proposal;
  forged.mode.nativeModeIdentity = 2;
  EXPECT_EQ(f.Validate(forged), KWinNativeValidation::POLICY_MISMATCH);
}

TEST(TestKWinPhysicalModeCatalogue, R70ColourRequestsRequireExactSurfaceAndCatalogue)
{
  R70NativeRequestFixture f;
  const auto proposal = f.Resolve();
  ASSERT_EQ(proposal.decision, KWinOutputRequestDecision::PROPOSED);
  ++f.request.expectedPresentationSurfaceGeneration;
  EXPECT_EQ(f.Resolve().decision, KWinOutputRequestDecision::IDENTITY_MISMATCH);
  EXPECT_EQ(f.Validate(proposal), KWinNativeValidation::NOT_READY);
  --f.request.expectedPresentationSurfaceGeneration;
  ++f.request.expectedCatalogueGeneration;
  EXPECT_EQ(f.Resolve().decision, KWinOutputRequestDecision::NOT_READY);
  --f.request.expectedCatalogueGeneration;
  ++f.catalogue.resolverPublicationGeneration;
  EXPECT_EQ(f.Resolve().decision, KWinOutputRequestDecision::NOT_READY);
  EXPECT_EQ(ResolveKWinObservedRequest(f.observation, f.request, true, false).decision,
            KWinOutputRequestDecision::NOT_READY);
}

TEST(TestKWinPhysicalModeCatalogue, R70ColourRequestsRequireRestorableBaselineAndCapabilities)
{
  R70NativeRequestFixture f;
  EXPECT_EQ(f.Resolve(false).decision, KWinOutputRequestDecision::UNSUPPORTED);
  f.observation.device->hdrSupported = false;
  EXPECT_EQ(f.Resolve().decision, KWinOutputRequestDecision::UNSUPPORTED);
  f.observation.device->hdrSupported.reset();
  EXPECT_EQ(f.Resolve().decision, KWinOutputRequestDecision::NOT_READY);
  f.observation.device->hdrSupported = true;
  f.observation.device->wcgEnabled.reset();
  EXPECT_EQ(f.Resolve().decision, KWinOutputRequestDecision::NOT_READY);
  f.observation.device->wcgEnabled = false;
  f.observation.device->replicationSourceKnown = false;
  f.catalogue.replicationSourceKnown = false;
  EXPECT_EQ(f.Resolve().decision, KWinOutputRequestDecision::NOT_READY);
}

TEST(TestKWinPhysicalModeCatalogue, R70CombinedProposalCannotDropRequestedProperty)
{
  R70NativeRequestFixture f;
  f.request.changeMode = true;
  f.request.targetMode = {3840, 2160, 23976, 2};
  f.request.targetWcg = true;
  const auto proposal = f.Resolve();
  ASSERT_EQ(proposal.decision, KWinOutputRequestDecision::PROPOSED);
  EXPECT_TRUE(proposal.changeMode);
  EXPECT_TRUE(proposal.changeHdr);
  EXPECT_EQ(proposal.targetWcg, std::optional{true});
  EXPECT_EQ(f.Validate(proposal), KWinNativeValidation::ACCEPT);
  auto forged = proposal;
  forged.changeHdr = false;
  forged.hdrEnabled = false;
  EXPECT_EQ(f.Validate(forged), KWinNativeValidation::POLICY_MISMATCH);
  forged = proposal;
  forged.targetWcg.reset();
  EXPECT_EQ(f.Validate(forged), KWinNativeValidation::POLICY_MISMATCH);
}

TEST(TestKWinPhysicalModeCatalogue, R70WcgOnlyAndSatisfiedModeAreNotModeMutations)
{
  R70NativeRequestFixture f;
  f.request.changeHdr = false;
  f.request.changeMode = true;
  f.request.targetMode = {3840, 2160, 144000, 1};
  f.request.targetWcg = true;
  EXPECT_EQ(f.Resolve(true, false).decision, KWinOutputRequestDecision::UNSUPPORTED);
  const auto proposal = f.Resolve();
  ASSERT_EQ(proposal.decision, KWinOutputRequestDecision::PROPOSED);
  EXPECT_FALSE(proposal.changeMode);
  EXPECT_FALSE(proposal.changeHdr);
  EXPECT_EQ(proposal.targetWcg, std::optional{true});
  EXPECT_EQ(f.Validate(proposal), KWinNativeValidation::ACCEPT);
  f.request.targetWcg = false;
  EXPECT_EQ(f.Resolve().decision, KWinOutputRequestDecision::NO_CHANGE_REQUIRED);
}

TEST(TestKWinPhysicalModeCatalogue, R70NativeColourRevalidationRejectsChangedEvidence)
{
  R70NativeRequestFixture f;
  const auto proposal = f.Resolve();
  ASSERT_EQ(proposal.decision, KWinOutputRequestDecision::PROPOSED);
  f.native.published.wcgEnabled = true;
  EXPECT_EQ(f.Validate(proposal), KWinNativeValidation::STALE);
  f.native.published.wcgEnabled = false;
  f.native.published.hdrSupported = false;
  EXPECT_EQ(f.Validate(proposal), KWinNativeValidation::STALE);
  f.native.published.hdrSupported = true;
  f.native.published.replicationSourceUuid = "other";
  EXPECT_EQ(f.Validate(proposal), KWinNativeValidation::STALE);
  f.native.published.replicationSourceUuid.clear();
  f.native.modes[0].removed = true;
  EXPECT_EQ(f.Validate(proposal), KWinNativeValidation::STALE);
}

namespace
{
struct R70ConfigurationProjectionFixture : SharedSnapshotFixture
{
  R70ConfigurationProjectionFixture()
  {
    ++device.completedGeneration;
    device.hdrSupported = true;
    device.wcgSupported = true;
    device.wcgEnabled = false;
    observation = resolver.Resolve(selection, {device});
    (void)cataloguePublisher.Update(observation);
  }

  [[nodiscard]] QualifiedPhysicalDisplaySnapshot ColourSnapshot() const
  {
    auto snapshot = *Snapshot();
    snapshot.capabilities.nativeHdrSubmission = true;
    snapshot.capabilities.physicalHdrObservation = true;
    snapshot.capabilities.physicalHdrVerification = true;
    snapshot.capabilities.nativeWcgSubmission = true;
    snapshot.capabilities.physicalWcgObservation = true;
    snapshot.capabilities.physicalWcgVerification = true;
    return snapshot;
  }

  [[nodiscard]] std::optional<KWinOutputRequest> Request(
      const PhysicalDisplayModeIntent& intent, const QualifiedPhysicalDisplaySnapshot& snapshot) const
  {
    return BuildKWinOutputConfigurationRequest(intent, snapshot, *cataloguePublisher.Get(),
                                               observation, 13,
                                               std::chrono::steady_clock::now());
  }

  [[nodiscard]] KWinOutputRequestResult Proposal(const KWinOutputRequest& request) const
  {
    return ResolveKWinObservedRequest(observation, *cataloguePublisher.Get(), request, true,
                                      false, true);
  }
};
} // namespace

TEST(TestKWinPhysicalDisplayAdaptation, R70LegacyConfigurationProjectionRemainsModeOnly)
{
  SharedSnapshotFixture f;
  const auto snapshot = f.Snapshot();
  ASSERT_TRUE(snapshot);
  const auto shared = MakePlaybackIntent(*snapshot, {7, 1}, snapshot->inventory.modes[1]);
  const auto request = BuildKWinOutputConfigurationRequest(
      shared, *snapshot, *f.cataloguePublisher.Get(), f.observation, 13,
      std::chrono::steady_clock::now());
  ASSERT_TRUE(request);
  EXPECT_TRUE(request->changeMode);
  EXPECT_FALSE(request->RequiresColourWitness());
  const auto proposal = ResolveKWinObservedRequest(f.observation, *f.cataloguePublisher.Get(),
                                                   *request, false, false);
  const auto native = BuildKWinConfigurationTransactionIntent(proposal);
  ASSERT_TRUE(native);
  EXPECT_TRUE(native->changeMode);
  EXPECT_FALSE(native->RequiresColourWitness());
  EXPECT_EQ(native->targetNativeModeIdentity, 2u);
  EXPECT_EQ(native->refreshMilliHz, 23976);
}

TEST(TestKWinPhysicalDisplayAdaptation, R70HdrOnlyProjectionRetainsExactCurrentMode)
{
  R70ConfigurationProjectionFixture f;
  auto snapshot = f.ColourSnapshot();
  snapshot.capabilities.nativeModeSubmission = false;
  auto shared = MakePlaybackIntent(snapshot, {7, 1}, snapshot.inventory.modes[0]);
  shared.configuration.mode = PhysicalDisplayModeRequirement::RETAIN;
  shared.configuration.hdr = true;
  EXPECT_FALSE(shared.IsValid()); // Production ingress remains disabled.
  const auto request = f.Request(shared, snapshot);
  ASSERT_TRUE(request);
  EXPECT_FALSE(request->changeMode);
  EXPECT_TRUE(request->changeHdr);
  EXPECT_FALSE(request->targetWcg.has_value());
  const auto native = BuildKWinConfigurationTransactionIntent(f.Proposal(*request));
  ASSERT_TRUE(native);
  EXPECT_FALSE(native->changeMode);
  EXPECT_TRUE(native->changeHdr);
  EXPECT_TRUE(native->hdr);
  EXPECT_TRUE(native->RequiresColourWitness());
  EXPECT_EQ(native->targetNativeModeIdentity, f.device.currentModeIdentity);
}

TEST(TestKWinPhysicalDisplayAdaptation, R70CombinedProjectionPreservesAllDesiredProperties)
{
  R70ConfigurationProjectionFixture f;
  const auto snapshot = f.ColourSnapshot();
  auto shared = MakePlaybackIntent(snapshot, {7, 1}, snapshot.inventory.modes[1]);
  shared.configuration.hdr = true;
  shared.configuration.wcg = true;
  const auto request = f.Request(shared, snapshot);
  ASSERT_TRUE(request);
  EXPECT_TRUE(request->changeMode);
  EXPECT_TRUE(request->changeHdr);
  EXPECT_EQ(request->targetWcg, std::optional{true});
  const auto native = BuildKWinConfigurationTransactionIntent(f.Proposal(*request));
  ASSERT_TRUE(native);
  EXPECT_TRUE(native->changeMode);
  EXPECT_TRUE(native->changeHdr);
  EXPECT_EQ(native->targetWcg, std::optional{true});
  EXPECT_EQ(native->targetNativeModeIdentity, 2u);
}

TEST(TestKWinPhysicalDisplayAdaptation, R70SatisfiedColourIsPreservedWithoutMutation)
{
  R70ConfigurationProjectionFixture f;
  const auto snapshot = f.ColourSnapshot();
  auto shared = MakePlaybackIntent(snapshot, {7, 1}, snapshot.inventory.modes[1]);
  shared.configuration.hdr = false;
  shared.configuration.wcg = false;
  const auto request = f.Request(shared, snapshot);
  ASSERT_TRUE(request);
  const auto native = BuildKWinConfigurationTransactionIntent(f.Proposal(*request));
  ASSERT_TRUE(native);
  EXPECT_TRUE(native->changeMode);
  EXPECT_FALSE(native->changeHdr);
  EXPECT_FALSE(native->targetWcg.has_value());
  EXPECT_TRUE(native->RequiresColourWitness());
  EXPECT_FALSE(native->hdr);
  shared.target = snapshot.inventory.modes[0];
  const auto satisfied = f.Request(shared, snapshot);
  ASSERT_TRUE(satisfied);
  const auto proposal = f.Proposal(*satisfied);
  EXPECT_EQ(proposal.decision, KWinOutputRequestDecision::NO_CHANGE_REQUIRED);
  EXPECT_FALSE(BuildKWinConfigurationTransactionIntent(proposal));
}

TEST(TestKWinPhysicalDisplayAdaptation, R70ProjectionRejectsMixedEvidenceAndMissingVerification)
{
  R70ConfigurationProjectionFixture f;
  auto snapshot = f.ColourSnapshot();
  auto shared = MakePlaybackIntent(snapshot, {7, 1}, snapshot.inventory.modes[0]);
  shared.configuration.mode = PhysicalDisplayModeRequirement::RETAIN;
  shared.configuration.hdr = true;
  ASSERT_TRUE(f.Request(shared, snapshot));
  snapshot.currentObservation->colour.wcgEnabled = true;
  EXPECT_FALSE(f.Request(shared, snapshot));
  snapshot = f.ColourSnapshot();
  ++snapshot.currentObservation->identity.generation;
  EXPECT_FALSE(f.Request(shared, snapshot));
  snapshot = f.ColourSnapshot();
  snapshot.capabilities.physicalWcgVerification = false;
  EXPECT_FALSE(f.Request(shared, snapshot));
  snapshot = f.ColourSnapshot();
  shared.target = snapshot.inventory.modes[1];
  EXPECT_FALSE(f.Request(shared, snapshot));
}

TEST(TestKWinPhysicalDisplayAdaptation, R70SupersessionComparesFullDesiredConfiguration)
{
  R70ConfigurationProjectionFixture f;
  const auto snapshot = f.ColourSnapshot();
  auto old = MakePlaybackIntent(snapshot, {7, 1}, snapshot.inventory.modes[0]);
  old.configuration.mode = PhysicalDisplayModeRequirement::RETAIN;
  old.configuration.hdr = true;
  auto next = old;
  ++next.identity.sequence;
  EXPECT_TRUE(SameKWinDesiredConfiguration(old, next));
  next.configuration.hdr = false;
  EXPECT_FALSE(SameKWinDesiredConfiguration(old, next));
  next = old;
  next.configuration.wcg = false;
  EXPECT_FALSE(SameKWinDesiredConfiguration(old, next));
  next = old;
  next.configuration.mode = PhysicalDisplayModeRequirement::SELECT;
  EXPECT_FALSE(SameKWinDesiredConfiguration(old, next));
  next = old;
  next.target = snapshot.inventory.modes[1];
  EXPECT_FALSE(SameKWinDesiredConfiguration(old, next));
}

TEST(TestKWinPhysicalDisplayAdaptation, R70ProjectedCombinedTransactionReconcilesExactWitness)
{
  R70ConfigurationProjectionFixture f;
  const auto snapshot = f.ColourSnapshot();
  auto shared = MakePlaybackIntent(snapshot, {7, 1}, snapshot.inventory.modes[1]);
  shared.configuration.hdr = true;
  shared.configuration.wcg = true;
  const auto request = f.Request(shared, snapshot);
  ASSERT_TRUE(request);
  const auto proposal = f.Proposal(*request);
  const auto intent = BuildKWinConfigurationTransactionIntent(proposal);
  ASSERT_TRUE(intent);

  KWinNativeDeviceView view;
  view.published = *f.observation.device;
  view.proxyValid = true;
  view.publishedComplete = true;
  for (const auto& mode : view.published.availableModes)
    view.modes.push_back({{mode.width, mode.height, mode.refreshMilliHz}, true, false,
                          true, true, mode.nativeModeIdentity});
  ASSERT_EQ(ValidateKWinNativeView(f.observation, *request, proposal, view),
            KWinNativeValidation::ACCEPT);

  auto baseline = MakeTransactionOutput(f.device.completedGeneration, f.device.currentModeIdentity,
                                        f.device.width, f.device.height, f.device.refreshMilliHz);
  baseline.identity = {f.device.uuid, f.device.edidDigest, f.device.deviceLifetime};
  baseline.catalogueGeneration = request->expectedCatalogueGeneration;
  baseline.presentationSurfaceGeneration = request->expectedPresentationSurfaceGeneration;
  baseline.waylandOutputGlobal = request->expectedWaylandOutputGlobal;
  baseline.hdr = f.device.hdrEnabled;
  baseline.hdrSupported = f.device.hdrSupported;
  baseline.wcgSupported = f.device.wcgSupported;
  baseline.wcgEnabled = f.device.wcgEnabled;
  baseline.observedAt = f.device.completedAt;
  const auto sharedBaseline = BuildKWinVerifiedPhysicalObservation(shared.output, baseline);
  ASSERT_TRUE(sharedBaseline);
  KWinOutputTransactionCallbackOwner owner;
  constexpr std::uint64_t token = 71;
  ASSERT_TRUE(owner.Begin(token, baseline, *intent));
  R70TestNativeConfiguration configuration;
  R70TestNativeProxy device, mode;
  bool applyIssued = false;
  EXPECT_EQ(SubmitKWinPreparedConfiguration(configuration, device, &mode, *intent, applyIssued,
                                           [&] { return owner.MarkSubmitted(token); },
                                           [&] { (void)owner.Cancel(token); }),
            KWinNativeSubmitResult::SUBMITTED);
  EXPECT_EQ(configuration.events,
            (std::vector<std::string>{"mode", "hdr-on", "wcg-on", "apply"}));
  ASSERT_TRUE(owner.MakeCallbacks(token).applied());
  auto observed = baseline;
  ++observed.deviceGeneration;
  ++observed.publicationGeneration;
  observed.currentModeIdentity = intent->targetNativeModeIdentity;
  observed.refreshMilliHz = intent->refreshMilliHz;
  observed.hdr = true;
  EXPECT_FALSE(owner.Observe(token, observed));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::ACKED);
  const auto partial = BuildKWinVerifiedPhysicalObservation(shared.output, observed);
  ASSERT_TRUE(partial);
  EXPECT_EQ(AssessPhysicalConfigurationEffect(shared, *sharedBaseline, *partial),
            PhysicalDisplayConfigurationEffect::DIVERGED);
  ++observed.deviceGeneration;
  ++observed.publicationGeneration;
  observed.wcgEnabled = true;
  ASSERT_TRUE(owner.Observe(token, observed));
  const auto witness = owner.VerifiedObservation(token);
  ASSERT_TRUE(witness);
  const auto physical = BuildKWinVerifiedPhysicalObservation(shared.output, *witness);
  ASSERT_TRUE(physical);
  EXPECT_EQ(physical->currentNativeModeIdentity, std::optional{shared.target.nativeModeIdentity});
  EXPECT_EQ(physical->colour.hdrEnabled, std::optional{true});
  EXPECT_EQ(physical->colour.wcgEnabled, std::optional{true});
  PhysicalDisplayTransactionOutcome outcome;
  outcome.request = shared.identity;
  outcome.origin = shared.origin;
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::PHYSICALLY_VERIFIED;
  outcome.transaction = MakeSharedTransaction(shared.identity, token);
  outcome.verifiedPhysicalState = physical;
  outcome.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
  outcome.configurationBaseline = BuildKWinConfigurationBaseline(*outcome.transaction, shared,
                                                                  baseline);
  ASSERT_TRUE(outcome.configurationBaseline);
  EXPECT_EQ(outcome.configurationBaseline->observation, *sharedBaseline);
  EXPECT_TRUE(MatchesVerifiedPhysicalConfigurationOutcome(outcome, shared));
  EXPECT_FALSE(outcome.CanStartAnotherNativeTransaction());
}

TEST(TestKWinManualModeTransaction, R70PostAckPartialModeChangeRetainsReconciliation)
{
  KWinOutputTransactionCallbackOwner owner;
  const auto baseline = R70ColourBaseline();
  auto intent = MakeModeIntent(2, 3840, 2160, 120000);
  intent.changeHdr = true;
  intent.hdr = true;
  ASSERT_TRUE(owner.Begin(81, baseline, intent));
  ASSERT_TRUE(owner.MarkSubmitted(81));
  ASSERT_TRUE(owner.MakeCallbacks(81).applied());
  auto observed = baseline;
  ++observed.deviceGeneration;
  ++observed.publicationGeneration;
  observed.observedAt = std::chrono::steady_clock::now() + std::chrono::milliseconds{1};
  observed.hdr = true;
  EXPECT_FALSE(owner.Observe(81, observed));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::ACKED);
  EXPECT_FALSE(owner.VerifiedObservation(81));
  ++observed.deviceGeneration;
  ++observed.publicationGeneration;
  observed.currentModeIdentity = 2;
  observed.refreshMilliHz = 120000;
  EXPECT_TRUE(owner.Observe(81, observed));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::VERIFIED);
}

TEST(TestKWinManualModeTransaction, R70PostAckUnexpectedHdrRetainsColourAwareReconciliation)
{
  KWinOutputTransactionCallbackOwner owner;
  const auto baseline = R70ColourBaseline();
  auto intent = MakeModeIntent(2, 3840, 2160, 120000);
  intent.requireColourWitness = true;
  ASSERT_TRUE(owner.Begin(82, baseline, intent));
  ASSERT_TRUE(owner.MarkSubmitted(82));
  ASSERT_TRUE(owner.MakeCallbacks(82).applied());
  auto observed = baseline;
  ++observed.deviceGeneration;
  ++observed.publicationGeneration;
  observed.observedAt = std::chrono::steady_clock::now() + std::chrono::milliseconds{1};
  observed.currentModeIdentity = 2;
  observed.refreshMilliHz = 120000;
  observed.hdr = true;
  EXPECT_FALSE(owner.Observe(82, observed));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::ACKED);
  EXPECT_FALSE(owner.VerifiedObservation(82));
  ++observed.deviceGeneration;
  ++observed.publicationGeneration;
  observed.hdr = baseline.hdr;
  EXPECT_TRUE(owner.Observe(82, observed));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::VERIFIED);
}

TEST(TestKWinPhysicalDisplayAdaptation, R70ConfigurationBaselineBindsExactNativeAuthority)
{
  R70ConfigurationProjectionFixture f;
  const auto snapshot = f.ColourSnapshot();
  auto shared = MakePlaybackIntent(snapshot, {7, 1}, snapshot.inventory.modes[0]);
  shared.configuration.mode = PhysicalDisplayModeRequirement::RETAIN;
  shared.configuration.hdr = true;
  const auto request = f.Request(shared, snapshot);
  ASSERT_TRUE(request);
  const auto transaction = MakeSharedTransaction(shared.identity, 71);
  auto native = MakeTransactionOutput(f.device.completedGeneration, f.device.currentModeIdentity,
                                      f.device.width, f.device.height, f.device.refreshMilliHz);
  native.identity = {f.device.uuid, f.device.edidDigest, f.device.deviceLifetime};
  native.catalogueGeneration = request->expectedCatalogueGeneration;
  native.presentationSurfaceGeneration = request->expectedPresentationSurfaceGeneration;
  native.waylandOutputGlobal = request->expectedWaylandOutputGlobal;
  native.hdr = f.device.hdrEnabled;
  native.hdrSupported = f.device.hdrSupported;
  native.wcgSupported = f.device.wcgSupported;
  native.wcgEnabled = f.device.wcgEnabled;
  native.observedAt = f.device.completedAt;
  const auto baseline = BuildKWinConfigurationBaseline(transaction, shared, native);
  ASSERT_TRUE(baseline);
  EXPECT_EQ(baseline->transaction, transaction);
  EXPECT_EQ(baseline->observation.identity.generation, f.device.completedGeneration);
  EXPECT_EQ(baseline->observation.identity.publisher.backend, "kwin-output-device-done");
  auto stale = native;
  ++stale.catalogueGeneration;
  EXPECT_FALSE(BuildKWinConfigurationBaseline(transaction, shared, stale));
  stale = native;
  ++stale.presentationSurfaceGeneration;
  EXPECT_FALSE(BuildKWinConfigurationBaseline(transaction, shared, stale));
  stale = native;
  ++stale.waylandOutputGlobal;
  EXPECT_FALSE(BuildKWinConfigurationBaseline(transaction, shared, stale));
  stale = native;
  ++stale.currentModeIdentity;
  EXPECT_FALSE(BuildKWinConfigurationBaseline(transaction, shared, stale));
  stale = native;
  stale.wcgEnabled.reset();
  EXPECT_FALSE(BuildKWinConfigurationBaseline(transaction, shared, stale));
  stale = native;
  ++stale.publicationGeneration;
  EXPECT_FALSE(BuildKWinConfigurationBaseline(transaction, shared, stale));
  auto foreign = transaction;
  ++foreign.request.sequence;
  EXPECT_FALSE(BuildKWinConfigurationBaseline(foreign, shared, native));
}

TEST(TestKWinPhysicalDisplayAdaptation, R70ConfigurationBaselineAndVerifiedReleaseAreImmutable)
{
  R70ConfigurationProjectionFixture f;
  const auto snapshot = f.ColourSnapshot();
  const DisplayModeRequestIdentity request{91, 1};
  const auto transaction = MakeSharedTransaction(request, 72);
  CKWinPhysicalDisplayAdaptation adapter;
  // Direct outcome ledger exercise; colour-bearing request ingress remains disabled.
  PhysicalDisplayTransactionOutcome outcome;
  outcome.request = request;
  outcome.transaction = transaction;
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::PREPARED;
  outcome.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
  outcome.configurationBaseline = PhysicalDisplayTransactionConfigurationBaseline{
      transaction, *snapshot.currentObservation};
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::SUBMITTED;
  auto changed = outcome;
  changed.configurationBaseline->observation.colour.hdrEnabled = true;
  EXPECT_FALSE(adapter.PublishOutcome(changed));
  changed = outcome;
  changed.configurationBaseline.reset();
  EXPECT_FALSE(adapter.PublishOutcome(changed));
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::PHYSICALLY_VERIFIED;
  outcome.verifiedPhysicalState = outcome.configurationBaseline->observation;
  ++outcome.verifiedPhysicalState->identity.generation;
  outcome.verifiedPhysicalState->colour.hdrEnabled = true;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  EXPECT_FALSE(adapter.ConsumeTerminalOutcome(request));
  outcome.nativeConfiguration = NativeConfigurationReleaseState::RELEASED;
  changed = outcome;
  ++changed.verifiedPhysicalState->identity.generation;
  EXPECT_FALSE(adapter.PublishOutcome(changed));
  changed = outcome;
  changed.configurationBaseline->observation.colour.wcgEnabled = true;
  EXPECT_FALSE(adapter.PublishOutcome(changed));
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  const auto terminal = adapter.ConsumeTerminalOutcome(request);
  ASSERT_TRUE(terminal);
  EXPECT_EQ(terminal->configurationBaseline, outcome.configurationBaseline);
  EXPECT_EQ(terminal->verifiedPhysicalState, outcome.verifiedPhysicalState);
}

TEST(TestKWinManualModeTransaction, R70ColourFailedCallbackRequiresFreshTerminalWitness)
{
  KWinOutputTransactionCallbackOwner owner;
  const auto baseline = R70ColourBaseline();
  KWinTransactionIntent intent;
  intent.changeHdr = true;
  intent.hdr = true;
  ASSERT_TRUE(owner.Begin(101, baseline, intent));
  ASSERT_TRUE(owner.MarkSubmitted(101));
  auto observed = baseline;
  ++observed.deviceGeneration;
  ++observed.publicationGeneration;
  observed.observedAt = std::chrono::steady_clock::now();
  EXPECT_FALSE(owner.Observe(101, observed));
  const auto callbacks = owner.MakeCallbacks(101);
  ASSERT_TRUE(callbacks.failed());
  EXPECT_FALSE(callbacks.failed());
  EXPECT_FALSE(callbacks.applied());
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::SUBMITTED);
  EXPECT_FALSE(owner.ResolveColourTerminal(101, std::chrono::steady_clock::now(),
                                           observed.deviceGeneration));
  ++observed.deviceGeneration;
  ++observed.publicationGeneration;
  observed.observedAt = std::chrono::steady_clock::now() + std::chrono::milliseconds{1};
  EXPECT_FALSE(owner.Observe(101, observed));
  const auto now = observed.observedAt + std::chrono::milliseconds{1};
  EXPECT_FALSE(owner.ResolveColourTerminal(100, now, observed.deviceGeneration));
  EXPECT_FALSE(owner.ResolveColourTerminal(101, now, observed.deviceGeneration - 1));
  ASSERT_TRUE(owner.ResolveColourTerminal(101, now, observed.deviceGeneration));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::FAILED);
  const auto result = owner.ColourTerminalResolution(101);
  ASSERT_TRUE(result);
  EXPECT_FALSE(result->applied);
  ASSERT_TRUE(result->observation);
  EXPECT_EQ(result->observation->deviceGeneration, observed.deviceGeneration);
  EXPECT_FALSE(owner.VerifiedObservation(101));
  EXPECT_FALSE(owner.ResolveColourTerminal(101, now, observed.deviceGeneration));
}

TEST(TestKWinManualModeTransaction, R70ColourTimeoutWithoutCallbackCannotResolve)
{
  KWinOutputTransactionCallbackOwner owner;
  const auto baseline = R70ColourBaseline();
  KWinTransactionIntent intent;
  intent.changeHdr = true;
  intent.hdr = true;
  ASSERT_TRUE(owner.Begin(102, baseline, intent));
  ASSERT_TRUE(owner.MarkSubmitted(102));
  ASSERT_TRUE(owner.MarkTimedOut(102));
  const auto now = std::chrono::steady_clock::now();
  EXPECT_FALSE(owner.ResolveColourTerminal(102, now + std::chrono::seconds{100}, {}));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::SUBMITTED);
  EXPECT_FALSE(owner.ColourTerminalResolution(102));
  ASSERT_TRUE(owner.MakeCallbacks(102).failed());
  EXPECT_FALSE(owner.ResolveColourTerminal(102, now + std::chrono::seconds{1}, {}));
  ASSERT_TRUE(owner.ResolveColourTerminal(102, now + std::chrono::seconds{21}, {}));
  const auto result = owner.ColourTerminalResolution(102);
  ASSERT_TRUE(result);
  EXPECT_FALSE(result->applied);
  EXPECT_FALSE(result->observation);
}

TEST(TestKWinManualModeTransaction, R70ColourAckMismatchResolvesOnlyAfterObservationWindow)
{
  KWinOutputTransactionCallbackOwner owner;
  const auto baseline = R70ColourBaseline();
  auto intent = MakeModeIntent(2, 3840, 2160, 120000);
  intent.changeHdr = true;
  intent.hdr = true;
  ASSERT_TRUE(owner.Begin(103, baseline, intent));
  ASSERT_TRUE(owner.MarkSubmitted(103));
  ASSERT_TRUE(owner.MakeCallbacks(103).applied());
  EXPECT_FALSE(owner.MakeCallbacks(103).failed());
  auto partial = baseline;
  ++partial.deviceGeneration;
  ++partial.publicationGeneration;
  partial.hdr = true;
  partial.observedAt = std::chrono::steady_clock::now() + std::chrono::milliseconds{1};
  EXPECT_FALSE(owner.Observe(103, partial));
  ASSERT_TRUE(owner.MarkTimedOut(103));
  EXPECT_FALSE(owner.ResolveColourTerminal(103, partial.observedAt,
                                           partial.deviceGeneration));
  ASSERT_TRUE(owner.ResolveColourTerminal(103, partial.observedAt + std::chrono::seconds{20},
                                          partial.deviceGeneration));
  const auto result = owner.ColourTerminalResolution(103);
  ASSERT_TRUE(result);
  EXPECT_TRUE(result->applied);
  ASSERT_TRUE(result->observation);
  EXPECT_TRUE(result->observation->hdr);
  EXPECT_EQ(result->observation->currentModeIdentity, baseline.currentModeIdentity);
  EXPECT_FALSE(owner.VerifiedObservation(103));
}

TEST(TestKWinManualModeTransaction, R70ColourReplacementCannotCertifyOriginalEffect)
{
  KWinOutputTransactionCallbackOwner owner;
  const auto baseline = R70ColourBaseline();
  KWinTransactionIntent intent;
  intent.changeHdr = true;
  intent.hdr = true;
  ASSERT_TRUE(owner.Begin(104, baseline, intent));
  ASSERT_TRUE(owner.MarkSubmitted(104));
  auto replacement = baseline;
  ++replacement.identity.deviceLifetime;
  ++replacement.deviceGeneration;
  ++replacement.publicationGeneration;
  replacement.observedAt = std::chrono::steady_clock::now();
  EXPECT_FALSE(owner.Observe(104, replacement));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::SUBMITTED);
  ASSERT_TRUE(owner.MarkTimedOut(104));
  ASSERT_TRUE(owner.MakeCallbacks(104).failed());
  EXPECT_FALSE(owner.Observe(104, replacement));
  ASSERT_TRUE(owner.ResolveColourTerminal(104, std::chrono::steady_clock::now() +
                                                   std::chrono::seconds{21},
                                          replacement.deviceGeneration));
  const auto result = owner.ColourTerminalResolution(104);
  ASSERT_TRUE(result);
  EXPECT_FALSE(result->observation);
}

TEST(TestKWinPhysicalDisplayAdaptation, R70ColourTerminalProjectionAndReleaseRemainBound)
{
  using Kind = PhysicalDisplayTransactionOutcomeKind;
  using Effect = PhysicalDisplayConfigurationEffect;
  R70ConfigurationProjectionFixture f;
  const auto snapshot = f.ColourSnapshot();
  auto shared = MakePlaybackIntent(snapshot, {7, 1}, snapshot.inventory.modes[1]);
  shared.configuration.hdr = true;
  shared.configuration.wcg = true;
  const auto request = f.Request(shared, snapshot);
  ASSERT_TRUE(request);
  const auto intent = BuildKWinConfigurationTransactionIntent(f.Proposal(*request));
  ASSERT_TRUE(intent);
  auto baseline = MakeTransactionOutput(f.device.completedGeneration, f.device.currentModeIdentity,
                                        f.device.width, f.device.height, f.device.refreshMilliHz);
  baseline.identity = {f.device.uuid, f.device.edidDigest, f.device.deviceLifetime};
  baseline.catalogueGeneration = request->expectedCatalogueGeneration;
  baseline.presentationSurfaceGeneration = request->expectedPresentationSurfaceGeneration;
  baseline.waylandOutputGlobal = request->expectedWaylandOutputGlobal;
  baseline.hdr = f.device.hdrEnabled;
  baseline.hdrSupported = f.device.hdrSupported;
  baseline.wcgSupported = f.device.wcgSupported;
  baseline.wcgEnabled = f.device.wcgEnabled;
  baseline.observedAt = f.device.completedAt;
  constexpr std::uint64_t token = 105;
  const auto transaction = MakeSharedTransaction(shared.identity, token);
  KWinOutputTransactionCallbackOwner owner;
  ASSERT_TRUE(owner.Begin(token, baseline, *intent));
  ASSERT_TRUE(owner.MarkSubmitted(token));
  ASSERT_TRUE(owner.MakeCallbacks(token).failed());
  auto partial = baseline;
  ++partial.deviceGeneration;
  ++partial.publicationGeneration;
  partial.hdr = true;
  partial.observedAt = std::chrono::steady_clock::now() + std::chrono::milliseconds{1};
  EXPECT_FALSE(owner.Observe(token, partial));
  ASSERT_TRUE(owner.ResolveColourTerminal(token, partial.observedAt, partial.deviceGeneration));
  const auto terminal = owner.ColourTerminalResolution(token);
  ASSERT_TRUE(terminal);
  auto foreign = transaction;
  ++foreign.sequence;
  EXPECT_FALSE(BuildKWinColourTerminalResolutionEvidence(foreign, shared, baseline, *terminal));
  auto changed = *terminal;
  ASSERT_TRUE(changed.observation);
  changed.observation->identity = baseline.identity;
  ++changed.observation->identity.deviceLifetime;
  EXPECT_FALSE(BuildKWinColourTerminalResolutionEvidence(transaction, shared, baseline, changed));

  CKWinPhysicalDisplayAdaptation adapter;
  PhysicalDisplayTransactionOutcome outcome;
  outcome.request = shared.identity;
  outcome.origin = shared.origin;
  outcome.transaction = transaction;
  outcome.configurationBaseline = BuildKWinConfigurationBaseline(transaction, shared, baseline);
  ASSERT_TRUE(outcome.configurationBaseline);
  outcome.outcome = Kind::PREPARED;
  outcome.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  outcome.outcome = Kind::SUBMITTED;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  outcome.outcome = Kind::FAILED_AFTER_SUBMISSION_RESOLVED;
  outcome.resolutionEvidence =
      BuildKWinColourTerminalResolutionEvidence(transaction, shared, baseline, *terminal);
  ASSERT_TRUE(outcome.resolutionEvidence);
  EXPECT_EQ(AssessTerminalColourConfigurationEffect(outcome, shared),
            std::optional{Effect::DIVERGED});
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  EXPECT_FALSE(adapter.ConsumeTerminalOutcome(shared.identity));
  outcome.nativeConfiguration = NativeConfigurationReleaseState::RELEASED;
  auto rewritten = outcome;
  rewritten.resolutionEvidence->physicalObservation.reset();
  EXPECT_FALSE(adapter.PublishOutcome(rewritten));
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  const auto consumed = adapter.ConsumeTerminalOutcome(shared.identity);
  ASSERT_TRUE(consumed);
  EXPECT_EQ(AssessTerminalColourConfigurationEffect(*consumed, shared),
            std::optional{Effect::DIVERGED});
  EXPECT_FALSE(MakeKodiVerifiedPhysicalConfiguration(
      *consumed, shared, {7}, PhysicalDisplayRestorationScope::MODE_AND_COLOUR));
}

TEST(TestKWinManualModeRequest, R70ManualColourSyntaxAndExplicitPermission)
{
  const auto request = ParseKWinManualModeRequest(
      "17 7 42 9 uuid-1 edid-1 3 2 4096 2160 60000 retain off on");
  ASSERT_TRUE(request);
  EXPECT_TRUE(request->retainMode);
  EXPECT_EQ(request->hdr, std::optional{false});
  EXPECT_EQ(request->wcg, std::optional{true});
  EXPECT_TRUE(request->HasColourConfiguration());
  const auto legacy = ParseKWinManualModeRequest(
      "17 7 42 9 uuid-1 edid-1 3 2 4096 2160 60000");
  ASSERT_TRUE(legacy);
  EXPECT_FALSE(legacy->HasColourConfiguration());
  EXPECT_FALSE(ParseKWinManualModeRequest(
      "17 7 42 9 uuid-1 edid-1 3 2 4096 2160 60000 retain keep keep"));
  EXPECT_FALSE(ParseKWinManualModeRequest(
      "17 7 42 9 uuid-1 edid-1 3 2 4096 2160 60000 retain on"));
  EXPECT_FALSE(ParseKWinManualModeRequest(
      "17 7 42 9 uuid-1 edid-1 3 2 4096 2160 60000 retain auto off"));
  EXPECT_FALSE(KWinManualColourPermissionEnabled(true, true, nullptr));
  EXPECT_FALSE(KWinManualColourPermissionEnabled(true, true, "1"));
  EXPECT_FALSE(KWinManualColourPermissionEnabled(false, true, "QUALIFIED_MANUAL_COLOUR_REQUESTS"));
  EXPECT_FALSE(KWinManualColourPermissionEnabled(true, false, "QUALIFIED_MANUAL_COLOUR_REQUESTS"));
  EXPECT_TRUE(KWinManualColourPermissionEnabled(true, true, "QUALIFIED_MANUAL_COLOUR_REQUESTS"));
}

TEST(TestKWinPhysicalDisplayAdaptation, R70ManualColourAdmissionPreservesExactIntent)
{
  R70ConfigurationProjectionFixture f;
  const auto snapshot = f.ColourSnapshot();
  const auto& catalogue = *f.cataloguePublisher.Get();
  auto manual = MakeManualRequest(catalogue, 21, catalogue.modes[0]);
  manual.retainMode = true;
  manual.hdr = true;
  manual.wcg = false;
  const DisplayModeRequestIdentity identity{13, manual.requestSequence};
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
  const auto shared = BuildManualPhysicalModeIntent(manual, identity, deadline, catalogue,
                                                    f.observation, snapshot);
  ASSERT_TRUE(shared);
  EXPECT_FALSE(shared->IsValid()); // No legacy or automatic ingress expansion.
  EXPECT_TRUE(IsKWinNativeIntentQualified(*shared, snapshot, std::chrono::steady_clock::now()));
  const auto roundtrip = ProjectKWinIntentToNativeRequest(*shared, snapshot, catalogue, f.observation);
  ASSERT_TRUE(roundtrip);
  EXPECT_EQ(*roundtrip, manual);
  CKWinPhysicalDisplayAdaptation adapter;
  auto availability = MakeAvailability();
  adapter.PublishSnapshot(snapshot, availability);
  EXPECT_EQ(adapter.PublishManual(manual, identity, deadline), KWinIntentPublishResult::DISABLED);
  availability.manualColourRequestPermitted = true;
  adapter.PublishSnapshot(snapshot, availability);
  EXPECT_EQ(adapter.PublishManual(manual, identity, deadline), KWinIntentPublishResult::ACCEPTED);
  auto altered = *shared;
  altered.configuration.wcg.reset();
  EXPECT_FALSE(adapter.SetPendingIntent(identity, altered));
  EXPECT_TRUE(adapter.SetPendingIntent(identity, *shared));
  auto automatic = MakePlaybackIntent(snapshot, {91, 1}, snapshot.inventory.modes[0]);
  automatic.configuration = shared->configuration;
  EXPECT_FALSE(IsKWinNativeIntentAdmissible(automatic));
  EXPECT_EQ(adapter.PublishIntent(automatic), KWinIntentPublishResult::DISABLED);
  auto wrongMode = MakeManualRequest(catalogue, 21, catalogue.modes[1]);
  wrongMode.retainMode = true;
  wrongMode.hdr = true;
  EXPECT_FALSE(BuildManualPhysicalModeIntent(wrongMode, identity, deadline, catalogue,
                                             f.observation, snapshot));
  auto missing = snapshot;
  missing.capabilities.physicalWcgVerification = false;
  EXPECT_FALSE(BuildManualPhysicalModeIntent(manual, identity, deadline, catalogue,
                                             f.observation, missing));
  const auto projected = f.Request(*shared, snapshot);
  ASSERT_TRUE(projected);
  const auto native = BuildKWinConfigurationTransactionIntent(f.Proposal(*projected));
  ASSERT_TRUE(native);
  EXPECT_FALSE(native->changeMode);
  EXPECT_TRUE(native->changeHdr);
  EXPECT_TRUE(native->hdr);
  EXPECT_FALSE(native->targetWcg.has_value());
}

TEST(TestKWinPhysicalDisplayAdaptation, R70ManualColourVerifiedReleaseDoesNotCreatePlaybackOwner)
{
  R70ConfigurationProjectionFixture f;
  const auto snapshot = f.ColourSnapshot();
  const auto& catalogue = *f.cataloguePublisher.Get();
  auto manual = MakeManualRequest(catalogue, 22, catalogue.modes[0]);
  manual.retainMode = true;
  manual.hdr = true;
  manual.wcg = true;
  const DisplayModeRequestIdentity identity{13, manual.requestSequence};
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
  const auto shared = BuildManualPhysicalModeIntent(manual, identity, deadline, catalogue,
                                                    f.observation, snapshot);
  ASSERT_TRUE(shared);
  const auto request = f.Request(*shared, snapshot);
  ASSERT_TRUE(request);
  const auto proposal = f.Proposal(*request);
  const auto native = BuildKWinConfigurationTransactionIntent(proposal);
  ASSERT_TRUE(native);
  EXPECT_FALSE(native->changeMode);
  auto changed = *native;
  changed.targetWcg = false;
  EXPECT_NE(changed, *native);
  auto baseline = MakeTransactionOutput(f.device.completedGeneration, f.device.currentModeIdentity,
                                        f.device.width, f.device.height, f.device.refreshMilliHz);
  baseline.identity = {f.device.uuid, f.device.edidDigest, f.device.deviceLifetime};
  baseline.catalogueGeneration = request->expectedCatalogueGeneration;
  baseline.presentationSurfaceGeneration = request->expectedPresentationSurfaceGeneration;
  baseline.waylandOutputGlobal = request->expectedWaylandOutputGlobal;
  baseline.hdr = f.device.hdrEnabled;
  baseline.hdrSupported = f.device.hdrSupported;
  baseline.wcgSupported = f.device.wcgSupported;
  baseline.wcgEnabled = f.device.wcgEnabled;
  baseline.observedAt = f.device.completedAt;
  constexpr std::uint64_t token = 111;
  const auto transaction = MakeSharedTransaction(identity, token);
  CKWinPhysicalDisplayAdaptation adapter;
  auto availability = MakeAvailability();
  availability.manualColourRequestPermitted = true;
  adapter.PublishSnapshot(snapshot, availability);
  ASSERT_EQ(adapter.PublishManual(manual, identity, deadline), KWinIntentPublishResult::ACCEPTED);
  ASSERT_TRUE(adapter.SetPendingIntent(identity, *shared));
  ASSERT_EQ(adapter.BeginNativePreparation(identity, std::chrono::steady_clock::now()),
            KWinPendingSubmissionResult::CLAIMED);
  PhysicalDisplayTransactionOutcome outcome;
  outcome.request = identity;
  outcome.origin = shared->origin;
  outcome.transaction = transaction;
  outcome.configurationBaseline = BuildKWinConfigurationBaseline(transaction, *shared, baseline);
  ASSERT_TRUE(outcome.configurationBaseline);
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::PREPARED;
  outcome.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  ASSERT_EQ(adapter.CommitNativeSubmission(identity, std::chrono::steady_clock::now()),
            KWinPendingSubmissionResult::CLAIMED);
  KWinOutputTransactionCallbackOwner owner;
  ASSERT_TRUE(owner.Begin(token, baseline, *native));
  R70TestNativeConfiguration configuration;
  R70TestNativeProxy device;
  bool issued = false;
  EXPECT_EQ(SubmitKWinPreparedConfiguration(configuration, device,
                                           static_cast<const R70TestNativeProxy*>(nullptr),
                                           *native, issued,
                                           [&] { return owner.MarkSubmitted(token); },
                                           [&] { (void)owner.Cancel(token); }),
            KWinNativeSubmitResult::SUBMITTED);
  EXPECT_EQ(configuration.events, (std::vector<std::string>{"hdr-on", "wcg-on", "apply"}));
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::SUBMITTED;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  ASSERT_TRUE(owner.MakeCallbacks(token).applied());
  auto observed = baseline;
  ++observed.deviceGeneration;
  ++observed.publicationGeneration;
  observed.observedAt = std::chrono::steady_clock::now() + std::chrono::milliseconds{1};
  observed.hdr = true;
  observed.wcgEnabled = true;
  ASSERT_TRUE(owner.Observe(token, observed));
  ASSERT_TRUE(owner.VerifiedObservation(token));
  outcome.verifiedPhysicalState = BuildKWinVerifiedPhysicalObservation(shared->output,
                                                                         *owner.VerifiedObservation(token));
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::PHYSICALLY_VERIFIED;
  ASSERT_TRUE(MatchesVerifiedPhysicalConfigurationOutcome(outcome, *shared));
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  EXPECT_FALSE(adapter.ConsumeTerminalOutcome(identity));
  outcome.nativeConfiguration = NativeConfigurationReleaseState::RELEASED;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  ASSERT_TRUE(adapter.FinishNativeSubmission(identity));
  const auto consumed = adapter.ConsumeTerminalOutcome(identity);
  ASSERT_TRUE(consumed);
  EXPECT_FALSE(MakeKodiVerifiedPhysicalConfiguration(*consumed, *shared, {7},
                                                     PhysicalDisplayRestorationScope::MODE_AND_COLOUR));
}

TEST(TestKWinPhysicalDisplayAdaptation, R70ManualColourRevocationAndReplicationFailClosed)
{
  R70ConfigurationProjectionFixture f;
  const auto snapshot = f.ColourSnapshot();
  const auto& catalogue = *f.cataloguePublisher.Get();
  auto manual = MakeManualRequest(catalogue, 23, catalogue.modes[0]);
  manual.retainMode = true;
  manual.hdr = true;
  const DisplayModeRequestIdentity identity{13, manual.requestSequence};
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
  const auto shared = BuildManualPhysicalModeIntent(manual, identity, deadline, catalogue,
                                                    f.observation, snapshot);
  ASSERT_TRUE(shared);
  CKWinPhysicalDisplayAdaptation adapter;
  auto availability = MakeAvailability();
  availability.manualColourRequestPermitted = true;
  adapter.PublishSnapshot(snapshot, availability);
  ASSERT_EQ(adapter.PublishManual(manual, identity, deadline), KWinIntentPublishResult::ACCEPTED);
  ASSERT_TRUE(adapter.SetPendingIntent(identity, *shared));
  ASSERT_EQ(adapter.BeginNativePreparation(identity, std::chrono::steady_clock::now()),
            KWinPendingSubmissionResult::CLAIMED);
  availability.manualColourRequestPermitted = false;
  adapter.PublishSnapshot(snapshot, availability);
  EXPECT_EQ(adapter.CommitNativeSubmission(identity, std::chrono::steady_clock::now()),
            KWinPendingSubmissionResult::SUPERSEDED);
  auto other = f.device;
  other.uuid = "other";
  ++other.deviceLifetime;
  other.replicationSourceKnown = true;
  other.replicationSourceUuid.clear();
  const auto independent = [&](const std::vector<KWinOutputDeviceEvidence>& inventory) {
    return KWinOutputCanBeChangedIndependently(f.device.uuid, f.device.deviceLifetime,
                                              f.device.replicationSourceKnown,
                                              f.device.replicationSourceUuid, inventory);
  };
  EXPECT_TRUE(independent({f.device, other}));
  other.replicationSourceUuid = f.device.uuid;
  EXPECT_FALSE(independent({f.device, other}));
  other.replicationSourceUuid.clear();
  other.replicationSourceKnown = false;
  EXPECT_FALSE(independent({f.device, other}));
}

TEST(TestKWinPhysicalDisplayAdaptation, R70PlaybackColourPermissionIndependentOfManual)
{
  EXPECT_FALSE(KWinPlaybackColourRequestPermissionEnabled(false, false));
  EXPECT_FALSE(KWinPlaybackColourRequestPermissionEnabled(false, true));
  EXPECT_FALSE(KWinPlaybackColourRequestPermissionEnabled(true, false));
  EXPECT_TRUE(KWinPlaybackColourRequestPermissionEnabled(true, true));
  R70ConfigurationProjectionFixture f;
  const auto snapshot = f.ColourSnapshot();
  auto intent = MakePlaybackIntent(snapshot, {91, 1}, snapshot.inventory.modes[0]);
  intent.configuration.mode = PhysicalDisplayModeRequirement::RETAIN;
  intent.configuration.hdr = true;
  EXPECT_FALSE(IsKWinNativeIntentAdmissible(intent));
  EXPECT_TRUE(IsKWinNativeIntentAdmissible(intent, true));
  EXPECT_FALSE(ProjectKWinIntentToNativeRequest(intent, snapshot, *f.cataloguePublisher.Get(),
                                                f.observation));
  const auto native = ProjectKWinIntentToNativeRequest(intent, snapshot, *f.cataloguePublisher.Get(),
                                                      f.observation, true);
  ASSERT_TRUE(native);
  EXPECT_TRUE(native->retainMode);
  EXPECT_EQ(native->hdr, std::optional{true});
  EXPECT_FALSE(native->wcg);
  CKWinPhysicalDisplayAdaptation adapter;
  auto availability = MakeAvailability(false, true);
  adapter.PublishSnapshot(snapshot, availability);
  EXPECT_EQ(adapter.PublishIntent(intent), KWinIntentPublishResult::DISABLED);
  availability.internalColourRequestPermitted = true;
  adapter.PublishSnapshot(snapshot, availability);
  adapter.PublishPlaybackAuthorization({{9}, {4}, false, false, std::nullopt});
  adapter.PublishPlaybackPolicyRevision(DisplayAdaptationPolicyRevision{6});
  ASSERT_EQ(adapter.PublishIntent(intent), KWinIntentPublishResult::ACCEPTED);
  ASSERT_EQ(adapter.BeginNativePreparation(intent.identity, std::chrono::steady_clock::now()),
            KWinPendingSubmissionResult::CLAIMED);
  EXPECT_EQ(adapter.CommitNativeSubmission(intent.identity, std::chrono::steady_clock::now()),
            KWinPendingSubmissionResult::CLAIMED);
}

TEST(TestKWinPhysicalDisplayAdaptation, R70PlaybackColourRevocationAtSubmitForAdaptationAndRestore)
{
  R70ConfigurationProjectionFixture f;
  const auto snapshot = f.ColourSnapshot();
  for (const bool restoration : {false, true})
  {
    auto intent = MakePlaybackIntent(snapshot, {91, 1}, snapshot.inventory.modes[0]);
    intent.configuration.mode = PhysicalDisplayModeRequirement::RETAIN;
    intent.configuration.hdr = true;
    if (restoration)
    {
      intent.origin = DisplayModeRequestOrigin::PLAYBACK_SESSION_RESTORATION;
      intent.purpose = DisplayModeRequestPurpose::PLAYBACK_RESTORATION;
      intent.contentRevision.reset();
    }
    CKWinPhysicalDisplayAdaptation adapter;
    auto availability = MakeAvailability(false, true);
    availability.internalColourRequestPermitted = true;
    adapter.PublishSnapshot(snapshot, availability);
    adapter.PublishPlaybackAuthorization({{9}, {4}, false, false, std::nullopt});
    adapter.PublishPlaybackPolicyRevision(DisplayAdaptationPolicyRevision{6});
    ASSERT_EQ(adapter.PublishIntent(intent), KWinIntentPublishResult::ACCEPTED);
    ASSERT_EQ(adapter.BeginNativePreparation(intent.identity, std::chrono::steady_clock::now()),
              KWinPendingSubmissionResult::CLAIMED);
    availability.internalColourRequestPermitted = false;
    adapter.PublishSnapshot(snapshot, availability);
    EXPECT_EQ(adapter.CommitNativeSubmission(intent.identity, std::chrono::steady_clock::now()),
              KWinPendingSubmissionResult::SUPERSEDED);
  }
}

TEST(TestKWinPhysicalDisplayAdaptation, R70NativeClaimRejectsRevokedSameContentColourRequirement)
{
  R70ConfigurationProjectionFixture f;
  const auto snapshot = f.ColourSnapshot();
  for (const bool revoke : {false, true})
  {
    auto intent = MakePlaybackIntent(snapshot, {91, 1}, snapshot.inventory.modes[0]);
    intent.configuration.mode = PhysicalDisplayModeRequirement::RETAIN;
    intent.configuration.hdr = true;
    intent.nativeColourRequirement = PlaybackNativeColourRequirement::REQUIRE_HDR;
    CKWinPhysicalDisplayAdaptation adapter;
    auto availability = MakeAvailability(false, true);
    availability.internalColourRequestPermitted = true;
    adapter.PublishSnapshot(snapshot, availability);
    adapter.PublishPlaybackAuthorization({{9}, {4}, false, false, intent.nativeColourRequirement});
    adapter.PublishPlaybackPolicyRevision(DisplayAdaptationPolicyRevision{6});
    ASSERT_EQ(adapter.PublishIntent(intent), KWinIntentPublishResult::ACCEPTED);
    ASSERT_EQ(adapter.BeginNativePreparation(intent.identity, std::chrono::steady_clock::now()),
              KWinPendingSubmissionResult::CLAIMED);
    if (revoke)
      adapter.PublishPlaybackAuthorization({{9}, {4}, false, false, std::nullopt});
    EXPECT_EQ(adapter.CommitNativeSubmission(intent.identity, std::chrono::steady_clock::now()),
              revoke ? KWinPendingSubmissionResult::SUPERSEDED : KWinPendingSubmissionResult::CLAIMED);
  }
}

TEST(TestKWinPhysicalDisplayAdaptation, R70ModeOnlyWithinColourScopeDoesNotMarshalColour)
{
  R70ConfigurationProjectionFixture f;
  const auto snapshot = f.ColourSnapshot();
  auto intent = MakePlaybackIntent(snapshot, {91, 1}, snapshot.inventory.modes[1]);
  intent.configuration.requireColourWitness = true;
  ASSERT_TRUE(IsKWinNativeIntentAdmissible(intent, true));
  const auto request = f.Request(intent, snapshot);
  ASSERT_TRUE(request);
  EXPECT_TRUE(request->RequiresColourWitness());
  EXPECT_FALSE(request->changeHdr);
  EXPECT_FALSE(request->targetWcg);
  const auto native = BuildKWinConfigurationTransactionIntent(f.Proposal(*request));
  ASSERT_TRUE(native);
  EXPECT_TRUE(native->changeMode);
  EXPECT_TRUE(native->RequiresColourWitness());
  EXPECT_FALSE(native->changeHdr);
  EXPECT_FALSE(native->targetWcg);
}

TEST(TestKWinPhysicalDisplayAdaptation, AutomaticColourAdmissionWaitsForDecodedDecision)
{
  PlaybackVideoContentEvidence evidence;
  evidence.session = PlaybackSessionIdentity{1};
  evidence.contentRevision = PlaybackContentRevision{2};
  DisplayAdaptationPolicy policy;
  policy.revision = DisplayAdaptationPolicyRevision{1};
  policy.whitelistEligibility = VideoModeWhitelistEligibility::NOT_CONFIGURED;
  policy.automaticHdr = true;
  policy.automaticSdr = true;
  constexpr auto scope = PhysicalDisplayRestorationScope::MODE_AND_COLOUR;

  evidence.effectivePresentationCadence = {
      ExactPositiveRational{60000, 1001}, PlaybackEvidenceProvenance::CONFIGURED_STREAM,
      PlaybackEvidenceQualification::QUALIFIED};
  ASSERT_TRUE(evidence.IsValid());
  ASSERT_TRUE(policy.IsValid());
  EXPECT_FALSE(HasPlaybackNativeColourDecisionForAdmission(scope, evidence, policy));
  EXPECT_TRUE(HasPlaybackNativeColourDecisionForAdmission(
      PhysicalDisplayRestorationScope::MODE_ONLY, evidence, policy));

  auto decoded = evidence;
  decoded.nativeColourRequirement = {
      PlaybackNativeColourRequirement::REQUIRE_HDR,
      PlaybackEvidenceProvenance::RENDER_MANAGER_CONFIGURATION,
      PlaybackEvidenceQualification::QUALIFIED};
  ASSERT_TRUE(MergePlaybackNativeColourEvidence(evidence, decoded));
  EXPECT_TRUE(HasPlaybackNativeColourDecisionForAdmission(scope, evidence, policy));
  EXPECT_EQ(ResolvePlaybackNativeHdrTarget(evidence, policy), std::optional{true});

  decoded.nativeColourRequirement.value = PlaybackNativeColourRequirement::REQUIRE_SDR;
  ASSERT_TRUE(MergePlaybackNativeColourEvidence(evidence, decoded));
  EXPECT_TRUE(HasPlaybackNativeColourDecisionForAdmission(scope, evidence, policy));
  EXPECT_EQ(ResolvePlaybackNativeHdrTarget(evidence, policy), std::optional{false});

  for (const auto route : {PlaybackNativeColourRequirement::PRESERVE,
                           PlaybackNativeColourRequirement::NO_NATIVE_ROUTE})
  {
    decoded.nativeColourRequirement.value = route;
    ASSERT_TRUE(MergePlaybackNativeColourEvidence(evidence, decoded));
    EXPECT_TRUE(HasPlaybackNativeColourDecisionForAdmission(scope, evidence, policy));
    EXPECT_FALSE(ResolvePlaybackNativeHdrTarget(evidence, policy));
  }

  decoded.nativeColourRequirement = {};
  ASSERT_TRUE(MergePlaybackNativeColourEvidence(evidence, decoded));
  EXPECT_FALSE(HasPlaybackNativeColourDecisionForAdmission(scope, evidence, policy));

  policy.automaticHdr = false;
  policy.automaticSdr = false;
  EXPECT_TRUE(HasPlaybackNativeColourDecisionForAdmission(scope, evidence, policy));
}
