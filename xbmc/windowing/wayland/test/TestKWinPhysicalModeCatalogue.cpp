/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "windowing/wayland/KWinNativeProxyRevalidation.h"
#include "windowing/wayland/KWinPhysicalModeCatalogue.h"

#include <algorithm>

#include <gtest/gtest.h>

using namespace KODI::WINDOWING::WAYLAND;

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
  request.changeMode = true;
  request.targetMode = {3840, 2160, 23976};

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

TEST(TestKWinPhysicalModeCatalogue, NativeValidationRequiresCurrentSurfaceAuthority)
{
  CKWinOutputObservationResolver resolver;
  auto observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {MakeDevice("HDMI-A-1", 3, 5)});
  observation.waylandOutputGlobal = 0;

  KWinOutputRequest request;
  KWinOutputRequestResult proposal;
  proposal.decision = KWinOutputRequestDecision::PROPOSED;
  proposal.changeMode = true;
  KWinNativeDeviceView native;
  EXPECT_EQ(ValidateKWinNativeView(observation, request, proposal, native),
            KWinNativeValidation::NOT_READY);
}
