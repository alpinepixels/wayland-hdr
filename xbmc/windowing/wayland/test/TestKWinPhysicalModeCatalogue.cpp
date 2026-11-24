/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "windowing/wayland/KWinNativeProxyRevalidation.h"
#include "windowing/wayland/KWinManualModeRequest.h"
#include "windowing/wayland/KWinOutputTransactionCallbackOwner.h"
#include "windowing/wayland/KWinPhysicalModeCatalogue.h"
#include "windowing/wayland/KWinOutputPolicyProjection.h"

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
  EXPECT_FALSE(callbacks.applied());
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::ACKED);

  EXPECT_TRUE(owner.Observe(17, MakeTransactionOutput(6, 2, 4096, 2160, 60000)));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::VERIFIED);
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
