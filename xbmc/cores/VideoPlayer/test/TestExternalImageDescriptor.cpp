/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/ExternalImageDescriptor.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/ExternalImageDeviceDomain.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboBackend.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboImportedResource.h"

#include <cerrno>
#include <fcntl.h>
#include <memory>
#include <optional>
#include <type_traits>
#include <unistd.h>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;
using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
ExternalImageLayerDescriptor Layer(uint32_t index,
                                   uint32_t object,
                                   ExternalImageFormat format,
                                   uint32_t width,
                                   uint32_t height,
                                   uint8_t components,
                                   uint8_t sampleDepth,
                                   uint8_t storageDepth,
                                   uint8_t shift)
{
  ExternalImageLayerDescriptor layer;
  layer.planeIndex = index;
  layer.format = format;
  layer.objectIndex = object;
  layer.stride = width * storageDepth / 8 * components;
  layer.width = width;
  layer.height = height;
  layer.componentCount = components;
  layer.componentMapping = components == 1
                               ? std::array<int, 4>{PL_CHANNEL_Y, PL_CHANNEL_NONE, PL_CHANNEL_NONE,
                                                    PL_CHANNEL_NONE}
                               : std::array<int, 4>{PL_CHANNEL_CB, PL_CHANNEL_CR, PL_CHANNEL_NONE,
                                                    PL_CHANNEL_NONE};
  layer.sampleDepth = sampleDepth;
  layer.storageDepth = storageDepth;
  layer.bitShift = shift;
  return layer;
}

ExternalImageDescriptor Descriptor(int fd0, int fd1 = -1)
{
  ExternalImageDescriptor descriptor;
  descriptor.width = 1920;
  descriptor.height = 1080;
  descriptor.sourceFormat = {0x3231564e}; // diagnostic VA NV12 fourcc
  descriptor.objects.emplace_back(ExternalImageHandle{fd0}, 4 * 1024 * 1024,
                                  ExternalImageModifier::ImplicitOrUnknown());
  if (fd1 != -1)
    descriptor.objects.emplace_back(ExternalImageHandle{fd1}, 2 * 1024 * 1024,
                                    ExternalImageModifier::Explicit(0));
  descriptor.layers.push_back(Layer(0, 0, {0x20203852}, 1920, 1080, 1, 8, 8, 0));
  descriptor.layers.push_back(Layer(1, fd1 == -1 ? 0 : 1, {0x38385247}, 960, 540, 2, 8, 8, 0));
  descriptor.layers[1].offset = 2048;
  return descriptor;
}

class CTrackingLifetime final : public IImportedSourceLifetime
{
public:
  explicit CTrackingLifetime(int& releases) : m_releases(releases) {}
  ~CTrackingLifetime() override { ++m_releases; }

private:
  int& m_releases;
};

GraphicsExecutionContextIdentity Context(uint64_t generation)
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity::UNKNOWN, generation};
}
} // namespace

TEST(ExternalImageDescriptorTest, DescriptorAndObjectOwnershipAreMoveOnly)
{
  static_assert(!std::is_copy_constructible_v<ExternalImageHandle>);
  static_assert(!std::is_copy_constructible_v<ExternalImageObjectDescriptor>);
  static_assert(!std::is_copy_constructible_v<ExternalImageDescriptor>);

  const int fd = dup(STDIN_FILENO);
  ASSERT_NE(fd, -1);
  {
    auto descriptor = Descriptor(fd);
    auto moved = std::move(descriptor);
    EXPECT_TRUE(moved.IsStructurallyValid());
  }
  errno = 0;
  EXPECT_EQ(fcntl(fd, F_GETFD), -1);
  EXPECT_EQ(errno, EBADF);
}

TEST(ExternalImageDescriptorTest, PartialDescriptorFailureReleasesEveryOwnedHandle)
{
  const int fd0 = dup(STDIN_FILENO);
  const int fd1 = dup(STDIN_FILENO);
  ASSERT_NE(fd0, -1);
  ASSERT_NE(fd1, -1);
  {
    auto descriptor = Descriptor(fd0, fd1);
    descriptor.layers[1].objectIndex = 2;
    EXPECT_FALSE(descriptor.IsStructurallyValid());
  }
  EXPECT_EQ(fcntl(fd0, F_GETFD), -1);
  EXPECT_EQ(fcntl(fd1, F_GETFD), -1);
}

TEST(ExternalImageDescriptorTest, ImplicitModifierNeverNormalizesToLinear)
{
  const auto implicit = ExternalImageModifier::ImplicitOrUnknown();
  const auto linear = ExternalImageModifier::Explicit(0);
  EXPECT_NE(implicit, linear);
  EXPECT_EQ(implicit.state, ExternalImageModifierState::IMPLICIT_OR_UNKNOWN);
  EXPECT_EQ(linear.state, ExternalImageModifierState::EXPLICIT);
}

TEST(ExternalImageDescriptorTest, MultipleLayersMayShareObjectAndFramesMayUseSeveralObjects)
{
  const int fd0 = dup(STDIN_FILENO);
  const int fd1 = dup(STDIN_FILENO);
  ASSERT_NE(fd0, -1);
  ASSERT_NE(fd1, -1);
  auto shared = Descriptor(fd0);
  EXPECT_TRUE(shared.IsStructurallyValid());
  EXPECT_EQ(shared.objects.size(), 1U);
  EXPECT_EQ(shared.layers.size(), 2U);
  EXPECT_EQ(shared.layers[0].objectIndex, shared.layers[1].objectIndex);

  auto multiple = Descriptor(fd1, dup(STDIN_FILENO));
  EXPECT_TRUE(multiple.IsStructurallyValid());
  EXPECT_EQ(multiple.objects.size(), 2U);
  EXPECT_NE(multiple.layers[0].objectIndex, multiple.layers[1].objectIndex);
}

TEST(ExternalImageDescriptorTest, Nv12AndP010FirstScopeTopologyPreservesPacking)
{
  auto nv12 = Descriptor(dup(STDIN_FILENO));
  ASSERT_TRUE(nv12.IsStructurallyValid());
  EXPECT_EQ(nv12.layers[0].componentCount, 1);
  EXPECT_EQ(nv12.layers[1].componentCount, 2);
  EXPECT_EQ(nv12.layers[1].sampleDepth, 8);

  auto p010 = Descriptor(dup(STDIN_FILENO));
  p010.sourceFormat = {0x30313050};
  p010.layers[0] = Layer(0, 0, {0x20363152}, 1920, 1080, 1, 10, 16, 6);
  p010.layers[1] = Layer(1, 0, {0x32335247}, 960, 540, 2, 10, 16, 6);
  EXPECT_TRUE(p010.IsStructurallyValid());
  EXPECT_EQ(p010.layers[0].sampleDepth, 10);
  EXPECT_EQ(p010.layers[1].storageDepth, 16);
  EXPECT_EQ(p010.layers[1].bitShift, 6);
}

TEST(ExternalImageDescriptorTest, ExternalLayoutFingerprintRetainsModifierAndObjectRelationship)
{
  LibplaceboImportedResourceLayout layout;
  layout.sourceLayoutKind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  layout.decodedWidth = 1920;
  layout.decodedHeight = 1080;
  layout.sampleDepth = 10;
  layout.storageDepth = 16;
  layout.bitShift = 6;
  layout.planes = {{0, 1920, 1080, 1,
                    {PL_CHANNEL_Y, PL_CHANNEL_NONE, PL_CHANNEL_NONE, PL_CHANNEL_NONE}},
                   {1, 960, 540, 2,
                    {PL_CHANNEL_CB, PL_CHANNEL_CR, PL_CHANNEL_NONE, PL_CHANNEL_NONE}}};
  LibplaceboExternalImageLayout external;
  external.objectCount = 2;
  external.planes = {{{0x20363152}, 0, 4096, ExternalImageModifier::Explicit(0), 0, 3840},
                     {{0x32335247}, 1, 2048, ExternalImageModifier::Explicit(7), 512, 3840}};
  ASSERT_TRUE(layout.IsStructurallyValid());
  ASSERT_TRUE(external.IsStructurallyValid(layout.planes.size()));

  auto changed = external;
  changed.planes[1].modifier = ExternalImageModifier::ImplicitOrUnknown();
  EXPECT_NE(changed.planes[1].modifier, external.planes[1].modifier);
  changed = external;
  changed.planes[1].offset = 1024;
  EXPECT_NE(changed.planes[1].offset, external.planes[1].offset);
  changed = external;
  changed.planes[1].objectIndex = 0;
  EXPECT_NE(changed.planes[1].objectIndex, external.planes[1].objectIndex);
}

TEST(ExternalImageDescriptorTest, ImportedBundleRetainsTypedSourceLifetimeUntilExplicitTerminalRelease)
{
  int releases = 0;
  std::optional<LibplaceboImportedResourceBundle> bundle;
  {
    std::vector<LibplaceboImportedImageDescriptor> images;
    LibplaceboImportedResourceLayout layout;
    bundle.emplace(
        PresentationResourceLease::Primary({1, 2}), Context(3), LibplaceboFrameImporterKind::EXTERNAL_IMAGE,
        std::move(images), LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED,
        std::move(layout), std::nullopt,
        std::make_unique<CTrackingLifetime>(releases));
    EXPECT_TRUE(bundle->HasImportedSourceLifetime());
    EXPECT_EQ(releases, 0);
    // A source-frame/render-call scope does not release bundle ownership.
    EXPECT_EQ(bundle->executionContext, Context(3));
  }
  EXPECT_EQ(releases, 0);
  // The future importer reaches this same destruction only after exact
  // pl_tex retirement succeeds; a stale context cannot take this path.
  bundle.reset();
  EXPECT_EQ(releases, 1);
}

TEST(ExternalImageDescriptorTest, DeviceDomainAdmissionFailsClosedAndCapabilitiesRemainFalse)
{
  EXPECT_EQ(AdmitExternalImageDeviceDomain({}, {5}),
            ExternalImageDeviceDomainAdmission::MISSING_DECODE_DOMAIN);
  EXPECT_EQ(AdmitExternalImageDeviceDomain({5}, {}),
            ExternalImageDeviceDomainAdmission::MISSING_IMPORT_DOMAIN);
  EXPECT_EQ(AdmitExternalImageDeviceDomain({5}, {6}),
            ExternalImageDeviceDomainAdmission::INCOMPATIBLE_DOMAIN);
  EXPECT_EQ(AdmitExternalImageDeviceDomain({5}, {5}),
            ExternalImageDeviceDomainAdmission::ACCEPTED);

  const LibplaceboBackendCapabilities capabilities{};
  EXPECT_FALSE(capabilities.dmaBufTextureImport);
  EXPECT_FALSE(capabilities.dmaBufModifierQuery);
  EXPECT_EQ(capabilities.maxExternalImagePlanes, 0U);
}
