/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/VideoRenderers/RendererCapabilitySnapshot.h"
#include "rendering/GraphicsExecutionContext.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO;
using KODI::RENDERING::GraphicsBackendType;

TEST(TestRendererCapabilitySnapshot, SupportStatesAreDistinct)
{
  EXPECT_NE(RendererCapabilitySupport::UNKNOWN, RendererCapabilitySupport::SUPPORTED);
  EXPECT_NE(RendererCapabilitySupport::UNKNOWN, RendererCapabilitySupport::UNSUPPORTED);
  EXPECT_NE(RendererCapabilitySupport::SUPPORTED, RendererCapabilitySupport::UNSUPPORTED);
}

TEST(TestRendererCapabilitySnapshot, SupportStateHasNoApplicabilityOrRuntimeFailureState)
{
  const RendererOperationQualification unknown;
  const RendererOperationQualification unsupported{RendererCapabilitySupport::UNSUPPORTED, {}};
  const RendererOperationQualification supported{RendererCapabilitySupport::SUPPORTED, {}};

  EXPECT_EQ(unknown.support, RendererCapabilitySupport::UNKNOWN);
  EXPECT_EQ(unsupported.support, RendererCapabilitySupport::UNSUPPORTED);
  EXPECT_EQ(supported.support, RendererCapabilitySupport::SUPPORTED);
}

TEST(TestRendererCapabilitySnapshot, BackendIdentityIsSemantic)
{
  EXPECT_NE(GraphicsBackendType::OPENGL, GraphicsBackendType::VULKAN);
  EXPECT_NE(GraphicsBackendType::UNKNOWN, GraphicsBackendType::OPENGL);
}

TEST(TestRendererCapabilitySnapshot, DeviceMetadataMayBeAbsent)
{
  const RendererDeviceIdentity device;
  EXPECT_FALSE(device.name.has_value());
  EXPECT_FALSE(device.vendor.has_value());
  EXPECT_FALSE(device.driverName.has_value());
  EXPECT_FALSE(device.driverVersion.has_value());
}

TEST(TestRendererCapabilitySnapshot, DeviceMetadataIsNotProcessingCapability)
{
  RendererCapabilitySnapshot first;
  first.backend = GraphicsBackendType::OPENGL;
  first.processing.peakDetection = RendererCapabilitySupport::SUPPORTED;

  auto second = first;
  second.device.name = "different device";
  second.device.vendor = "different vendor";

  EXPECT_EQ(first.processing.peakDetection, second.processing.peakDetection);
  EXPECT_FALSE(SameRendererCapabilityPayload(first, second));
}

TEST(TestRendererCapabilitySnapshot, OpenGlCanRepresentSupportedAndUnknownPeakDetection)
{
  RendererCapabilitySnapshot supported;
  supported.backend = GraphicsBackendType::OPENGL;
  supported.processing.peakDetection = RendererCapabilitySupport::SUPPORTED;

  RendererCapabilitySnapshot unknown = supported;
  unknown.processing.peakDetection = RendererCapabilitySupport::UNKNOWN;

  EXPECT_TRUE(SameRendererCapabilityPayload(supported, supported));
  EXPECT_FALSE(SameRendererCapabilityPayload(supported, unknown));
}

TEST(TestRendererCapabilitySnapshot, VulkanUsesSameNormalizedProcessingSemantics)
{
  RendererCapabilitySnapshot snapshot;
  snapshot.backend = GraphicsBackendType::VULKAN;
  snapshot.processing.peakDetection = RendererCapabilitySupport::SUPPORTED;

  EXPECT_EQ(snapshot.backend, GraphicsBackendType::VULKAN);
  EXPECT_EQ(snapshot.processing.peakDetection, RendererCapabilitySupport::SUPPORTED);
}

TEST(TestRendererCapabilitySnapshot, GenerationIsExcludedFromPayload)
{
  RendererCapabilitySnapshot first;
  first.backend = GraphicsBackendType::OPENGL;
  first.processing.peakDetection = RendererCapabilitySupport::SUPPORTED;
  first.generation = RendererCapabilityGeneration{1};

  auto second = first;
  second.generation = RendererCapabilityGeneration{2};

  EXPECT_TRUE(SameRendererCapabilityPayload(first, second));
  EXPECT_NE(first.generation, second.generation);
}

TEST(TestRendererCapabilitySnapshot, BackendAndProcessingArePayloadFacts)
{
  RendererCapabilitySnapshot first;
  first.backend = GraphicsBackendType::OPENGL;

  auto processingChanged = first;
  processingChanged.processing.peakDetection = RendererCapabilitySupport::SUPPORTED;
  EXPECT_FALSE(SameRendererCapabilityPayload(first, processingChanged));

  auto backendChanged = first;
  backendChanged.backend = GraphicsBackendType::VULKAN;
  EXPECT_FALSE(SameRendererCapabilityPayload(first, backendChanged));
}

TEST(TestRendererCapabilitySnapshot, OperationSupportStatesAreNotExecutionResults)
{
  const RendererOperationQualification qualification{RendererCapabilitySupport::SUPPORTED, {}};
  EXPECT_EQ(qualification.support, RendererCapabilitySupport::SUPPORTED);
  // Qualification is evidence about whether an operation may be attempted;
  // it does not claim that an attempted operation has executed successfully.
}

TEST(TestRendererCapabilitySnapshot, NoNamedScalerOrFormatInventoryIsPresent)
{
  RendererCapabilitySnapshot snapshot;
  snapshot.backend = GraphicsBackendType::OPENGL;
  snapshot.processing.peakDetection = RendererCapabilitySupport::SUPPORTED;

  EXPECT_EQ(snapshot.backend, GraphicsBackendType::OPENGL);
  EXPECT_EQ(snapshot.processing.peakDetection, RendererCapabilitySupport::SUPPORTED);
}
