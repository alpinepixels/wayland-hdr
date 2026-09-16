#include "rendering/vulkan/VulkanCompletionAuthority.h"
#include "rendering/vulkan/VulkanDevice.h"
#include "rendering/vulkan/VulkanInstance.h"
#include "rendering/vulkan/VulkanLibplaceboBackend.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/ExternalImageDescriptor.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/ExternalImageDeviceDomain.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/ExternalImageRealization.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboBackend.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboImportedResource.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboExecutionDomain.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VulkanLibplaceboDmaBufImporter.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <iostream>
#include <optional>
#include <string>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include <drm_fourcc.h>
#include <libplacebo/colorspace.h>
#include <libplacebo/gpu.h>
#include <libplacebo/renderer.h>
#include <va/va.h>
#include <va/va_drm.h>
#include <va/va_drmcommon.h>
#include <vulkan/vulkan_wayland.h>
#include <wayland-client-core.h>

namespace
{
using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;
using namespace KODI::VIDEO;
using namespace KODI::VIDEO::LIBPLACEBO;

constexpr auto Expected = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);

void CloseDescriptor(ExternalImageDescriptor& descriptor)
{
  descriptor = ExternalImageDescriptor{};
}

std::optional<std::string> FindRenderNode()
{
  DIR* dir = opendir("/dev/dri");
  if (!dir)
    return std::nullopt;
  std::optional<std::string> result;
  while (auto* entry = readdir(dir))
  {
    if (std::strncmp(entry->d_name, "renderD", 7) != 0)
      continue;
    std::string path = std::string("/dev/dri/") + entry->d_name;
    struct stat st{};
    if (stat(path.c_str(), &st) == 0 &&
        GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(major(st.st_rdev), minor(st.st_rdev)) ==
            Expected)
    {
      result = std::move(path);
      break;
    }
  }
  closedir(dir);
  return result;
}

void WriteImage(VADisplay display, VAImage image, VABufferID buffer, bool p010, uint32_t width,
                uint32_t height)
{
  void* mapped = nullptr;
  if (vaMapBuffer(display, buffer, &mapped) != VA_STATUS_SUCCESS)
    return;
  auto* bytes = static_cast<uint8_t*>(mapped);
  const uint16_t dark = p010 ? static_cast<uint16_t>(64U << 6U) : 64U;
  const uint16_t bright = p010 ? static_cast<uint16_t>(768U << 6U) : 192U;
  const uint16_t chroma = p010 ? static_cast<uint16_t>(512U << 6U) : 128U;
  for (uint32_t y = 0; y < height; ++y)
  {
    auto* row = bytes + image.offsets[0] + y * image.pitches[0];
    for (uint32_t x = 0; x < width; ++x)
    {
      const uint16_t value = x < width / 2 ? dark : bright;
      if (p010)
        reinterpret_cast<uint16_t*>(row)[x] = value;
      else
        row[x] = static_cast<uint8_t>(value);
    }
  }
  const uint32_t chromaHeight = (height + 1) / 2;
  for (uint32_t y = 0; y < chromaHeight; ++y)
  {
    auto* row = bytes + image.offsets[1] + y * image.pitches[1];
    for (uint32_t x = 0; x < (width + 1) / 2; ++x)
    {
      if (p010)
      {
        reinterpret_cast<uint16_t*>(row)[x * 2] = chroma;
        reinterpret_cast<uint16_t*>(row)[x * 2 + 1] = chroma;
      }
      else
      {
        row[x * 2] = static_cast<uint8_t>(chroma);
        row[x * 2 + 1] = static_cast<uint8_t>(chroma);
      }
    }
  }
  vaUnmapBuffer(display, buffer);
}

VideoDecodedImageDescription Description(bool p010, uint32_t width, uint32_t height)
{
  VideoDecodedImageDescription result;
  result.sourceLayoutKind = VideoSourceLayoutKind::HARDWARE_PLANES;
  result.organization = VideoSourcePixelOrganization::YUV;
  result.chromaSubsampling = {true, 1, 1};
  result.decodedWidth = width;
  result.decodedHeight = height;
  result.packing = {static_cast<uint8_t>(p010 ? 10U : 8U),
                    static_cast<uint8_t>(p010 ? 16U : 8U),
                    static_cast<uint8_t>(p010 ? 6U : 0U),
                    p010 ? VideoSamplePacking::MSB_ALIGNED : VideoSamplePacking::LSB_ALIGNED};
  VideoDecodedImagePlaneDescription y;
  y.planeIndex = 0; y.width = width; y.height = height; y.componentCount = 1;
  y.components[0] = {VideoSourceComponentSemantic::LUMA, 0,
                     static_cast<uint8_t>(p010 ? 10U : 8U),
                     static_cast<uint8_t>(p010 ? 6U : 0U), 0, static_cast<uint8_t>(p010 ? 2U : 1U)};
  VideoDecodedImagePlaneDescription uv;
  uv.planeIndex = 1; uv.width = (width + 1) / 2; uv.height = (height + 1) / 2;
  uv.componentCount = 2;
  uv.components[0] = {VideoSourceComponentSemantic::CHROMA_BLUE, 1,
                      static_cast<uint8_t>(p010 ? 10U : 8U),
                      static_cast<uint8_t>(p010 ? 6U : 0U), 0,
                      static_cast<uint8_t>(p010 ? 4U : 2U)};
  uv.components[1] = {VideoSourceComponentSemantic::CHROMA_RED, 1,
                      static_cast<uint8_t>(p010 ? 10U : 8U),
                      static_cast<uint8_t>(p010 ? 6U : 0U),
                      static_cast<uint8_t>(p010 ? 2U : 1U),
                      static_cast<uint8_t>(p010 ? 4U : 2U)};
  result.planes = {y, uv};
  return result;
}

bool PrintAndBuildDescriptor(const VADRMPRIMESurfaceDescriptor& va, ExternalImageDescriptor& out)
{
  out.width = va.width; out.height = va.height; out.sourceFormat = {va.fourcc};
  std::cout << "export width=" << va.width << " height=" << va.height << " fourcc=" << va.fourcc
            << " objects=" << va.num_objects << " layers=" << va.num_layers << '\n';
  for (uint32_t i = 0; i < va.num_objects; ++i)
  {
    std::cout << "object " << i << " fd=" << va.objects[i].fd
              << " valid=" << (fcntl(va.objects[i].fd, F_GETFD) >= 0 ? "yes" : "no")
              << " size=" << va.objects[i].size << " modifier=0x" << std::hex
              << va.objects[i].drm_format_modifier << std::dec << '\n';
    const auto modifier = va.objects[i].drm_format_modifier == DRM_FORMAT_MOD_INVALID
                              ? ExternalImageModifier::ImplicitOrUnknown()
                              : ExternalImageModifier::Explicit(va.objects[i].drm_format_modifier);
    out.objects.emplace_back(ExternalImageHandle{va.objects[i].fd}, va.objects[i].size, modifier);
  }
  for (uint32_t i = 0; i < va.num_layers; ++i)
  {
    const auto& layer = va.layers[i];
    std::cout << "layer " << i << " drm=" << layer.drm_format << " planes=" << layer.num_planes << '\n';
    if (layer.num_planes != 1 || layer.object_index[0] >= va.num_objects)
      return false;
    std::cout << "layer " << i << " plane=0 object=" << layer.object_index[0]
              << " offset=" << layer.offset[0] << " pitch=" << layer.pitch[0] << '\n';
    out.layers.push_back({i, {layer.drm_format}, layer.object_index[0], layer.offset[0], layer.pitch[0]});
  }
  return out.IsStructurallyValid();
}

int Fail(const char* stage, const char* reason)
{
  std::cerr << "stage=" << stage << " result=" << reason << '\n';
  return 1;
}
} // namespace

int main()
{
  const auto renderNode = FindRenderNode();
  if (!renderNode)
    return Fail("drm_node", "CANONICAL_DEVICE_NOT_FOUND");
  const int drmFd = open(renderNode->c_str(), O_RDWR | O_CLOEXEC);
  if (drmFd < 0)
    return Fail("drm_open", "OPEN_FAILED");
  VADisplay vaDisplay = vaGetDisplayDRM(drmFd);
  int majorVersion{}, minorVersion{};
  if (!vaDisplay || vaInitialize(vaDisplay, &majorVersion, &minorVersion) != VA_STATUS_SUCCESS)
  {
    close(drmFd); return Fail("va_initialize", "VA_INITIALIZE_FAILED");
  }
  std::cout << "VA initialized version=" << majorVersion << '.' << minorVersion << " node="
            << *renderNode << " identity=226:128\n";

  wl_display* wayland = wl_display_connect(nullptr);
  if (!wayland)
  {
    vaTerminate(vaDisplay); close(drmFd); return Fail("wayland", "WAYLAND_CONNECTION_FAILED");
  }
  auto foundation = CreateVulkanBackendFoundation(SystemVulkanNativeApi(), Expected);
  if (!foundation.Succeeded())
  {
    wl_display_disconnect(wayland); vaTerminate(vaDisplay); close(drmFd);
    return Fail("vulkan_foundation", "FAILED");
  }
  const auto& selected = *foundation.deviceSelection.selected;
  VulkanDeviceNativeApi deviceApi{vkGetPhysicalDeviceQueueFamilyProperties,
                                  vkGetPhysicalDeviceWaylandPresentationSupportKHR,
                                  SystemVulkanNativeApi().enumerateDeviceExtensionProperties,
                                  vkGetPhysicalDeviceFeatures2, vkGetPhysicalDeviceProperties2,
                                  vkCreateDevice, vkDestroyDevice, vkGetDeviceQueue};
  auto deviceResult = CreateVulkanDevice(deviceApi, selected, wayland,
                                         {GraphicsBackendType::VULKAN, Expected, 0},
                                         foundation.instance->Get());
  if (!deviceResult.device)
    return Fail("vulkan_device", "FAILED");
  auto backendResult = CreateVulkanLibplaceboBackend(*deviceResult.device);
  if (!backendResult.Succeeded())
    return Fail("libplacebo", "IMPORT_FAILED");
  auto& device = *deviceResult.device;
  auto& backend = *backendResult.backend;
  const auto identity = device.ExecutionContext();
  LibplaceboBackendSnapshot snapshot{backend.Gpu()->log, backend.Gpu(), identity,
                                     {true, true, false, PL_MAX_PLANES,
                                      (backend.Gpu()->import_caps.tex & PL_HANDLE_DMA_BUF) != 0,
                                      true}, true,
                                     {LibplaceboExecutionDomainKind::EXPLICIT_DEVICE_QUEUE,
                                      identity.contextGeneration}};
  VulkanCompletionAuthority completion(device.Get(), device.QueueAuthority(), identity,
                                       {device.GraphicsFamily(), 0},
                                       device.TimelineSemaphoreMaxValueDifference());
  if (completion.Initialize() != VulkanCompletionCreateStatus::SUCCESS)
    return Fail("completion", "INITIALIZE_FAILED");

  const uint32_t width = 128, height = 64;
  for (const bool p010 : {false, true})
  {
    const uint32_t rtFormat = p010 ? VA_RT_FORMAT_YUV420_10BPP : VA_RT_FORMAT_YUV420;
    VASurfaceAttrib attr{};
    attr.flags = VA_SURFACE_ATTRIB_SETTABLE;
    attr.type = VASurfaceAttribPixelFormat;
    attr.value.type = VAGenericValueTypeInteger;
    attr.value.value.i = p010 ? VA_FOURCC_P010 : VA_FOURCC_NV12;
    VASurfaceID surface = VA_INVALID_ID;
    if (vaCreateSurfaces(vaDisplay, rtFormat, width, height, &surface, 1, &attr, 1) !=
        VA_STATUS_SUCCESS)
    {
      std::cout << (p010 ? "P010" : "NV12") << " VA_CREATE_UNAVAILABLE\n";
      continue;
    }
    VAImage image{};
    bool populated = vaDeriveImage(vaDisplay, surface, &image) == VA_STATUS_SUCCESS;
    if (populated)
    {
      WriteImage(vaDisplay, image, image.buf, p010, width, height);
      vaDestroyImage(vaDisplay, image.image_id);
    }
    if (!populated)
      std::cout << (p010 ? "P010" : "NV12") << " VA_MAP_UNAVAILABLE\n";
    vaSyncSurface(vaDisplay, surface);
    VADRMPRIMESurfaceDescriptor exported{};
    const auto exportStatus = vaExportSurfaceHandle(vaDisplay, surface,
        VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
        VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_SEPARATE_LAYERS, &exported);
    if (exportStatus != VA_STATUS_SUCCESS)
    {
      vaDestroySurfaces(vaDisplay, &surface, 1);
      std::cout << (p010 ? "P010" : "NV12") << " VA_EXPORT_UNAVAILABLE\n";
      continue;
    }
    ExternalImageDescriptor descriptor;
    if (!PrintAndBuildDescriptor(exported, descriptor))
    {
      CloseDescriptor(descriptor); vaDestroySurfaces(vaDisplay, &surface, 1);
      return Fail("descriptor", "MALFORMED");
    }
    const auto decoded = Description(p010, width, height);
    const auto readiness = ProducerReadinessEvidence::ProducerSynchronized(
        PresentationResourceLease::Primary({1, 1}), Expected, {1, surface});
    LibplaceboDmaBufImportRequest request{&descriptor,
        PresentationResourceLease::Primary({1, 1}), identity, snapshot,
        {identity, snapshot.executionDomain, LibplaceboExecutionLeaseStatus::ACCEPTED},
        Expected, decoded, {identity, true}, {1, surface}, readiness};
    CVulkanLibplaceboDmaBufImporter importer(backend.Gpu(), identity, Expected,
                                              device.Capabilities().DirectDmaBufImportCapable());
    if (importer.CanImport(request) != LibplaceboOperationStatus::SUCCESS)
    {
      std::cout << (p010 ? "P010" : "NV12") << " VULKAN_IMPORT_FAIL\n";
      CloseDescriptor(descriptor); vaDestroySurfaces(vaDisplay, &surface, 1); continue;
    }
    auto imported = importer.Import(request);
    if (!imported.imported)
    {
      std::cout << (p010 ? "P010" : "NV12") << " VULKAN_IMPORT_FAIL\n";
      CloseDescriptor(descriptor); vaDestroySurfaces(vaDisplay, &surface, 1); continue;
    }
    std::cout << (p010 ? "P010" : "NV12") << " IMPORT_PASS\n";
    pl_fmt outputFormat = pl_find_fmt(backend.Gpu(), PL_FMT_UNORM, 4, 8, 8,
                                      static_cast<pl_fmt_caps>(PL_FMT_CAP_RENDERABLE |
                                                               PL_FMT_CAP_HOST_READABLE));
    pl_tex_params outputParams{};
    outputParams.w = static_cast<int>(width);
    outputParams.h = static_cast<int>(height);
    outputParams.format = outputFormat;
    outputParams.renderable = true;
    outputParams.host_readable = true;
    pl_tex output = outputFormat ? pl_tex_create(backend.Gpu(), &outputParams) : nullptr;
    pl_renderer renderer = pl_renderer_create(backend.Gpu()->log, backend.Gpu());
    bool sampled = false;
    if (populated && output && renderer)
    {
      pl_frame source{}; source.num_planes = static_cast<int>(imported.imported->planes.size());
      for (int i = 0; i < source.num_planes; ++i) source.planes[i] = imported.imported->planes[i].plane;
      source.crop = {0, 0, static_cast<float>(width), static_cast<float>(height)};
      source.color = pl_color_space_bt709;
      pl_frame target{}; target.num_planes = 1; target.planes[0].texture = output;
      target.planes[0].components = 4;
      target.planes[0].component_mapping[0] = PL_CHANNEL_R;
      target.planes[0].component_mapping[1] = PL_CHANNEL_G;
      target.planes[0].component_mapping[2] = PL_CHANNEL_B;
      target.planes[0].component_mapping[3] = PL_CHANNEL_A;
      target.crop = source.crop;
      sampled = pl_render_image(renderer, &source, &target, &pl_render_default_params);
    }
    pl_gpu_flush(backend.Gpu());
    VulkanCompletionToken token;
    if (sampled && completion.IssueMarker(token) == VulkanCompletionIssueStatus::SUCCESS)
    {
      auto poll = VulkanCompletionPollStatus::PENDING;
      unsigned int count = 0;
      for (; count < 2000 && poll == VulkanCompletionPollStatus::PENDING; ++count)
      {
        poll = completion.Poll(token);
        if (poll == VulkanCompletionPollStatus::PENDING)
          std::this_thread::yield();
      }
      std::cout << "marker=" << token.timelineValue << " polls=" << count
                << " terminal=" << (poll == VulkanCompletionPollStatus::COMPLETE ? "COMPLETE" : "NO")
                << " wait/idle fallback=no\n";
      if (poll == VulkanCompletionPollStatus::COMPLETE)
        static_cast<void>(importer.Retire(*imported.imported, snapshot));
    }
    if (output)
    {
      std::vector<uint8_t> pixels(width * height * 4);
      pl_tex_transfer_params transfer{};
      transfer.tex = output;
      transfer.ptr = pixels.data();
      transfer.row_pitch = width * 4;
      const bool read = pl_tex_download(backend.Gpu(), &transfer);
      if (read)
      {
        const auto average = [](const std::vector<uint8_t>& p, uint32_t w, uint32_t x0,
                                uint32_t x1) {
          uint64_t sum = 0;
          for (uint32_t y = 0; y < 16; ++y)
          {
            for (uint32_t x = x0; x < x1; ++x)
              sum += p[(y * w + x) * 4];
          }
          return sum / (16 * (x1 - x0));
        };
        const auto dark = average(pixels, width, 0, width / 2);
        const auto bright = average(pixels, width, width / 2, width);
        std::cout << "pixel dark=" << dark << " bright=" << bright
                  << " validation=" << (bright > dark + 10 ? "PASS" : "FAIL") << '\n';
      }
      pl_tex_destroy(backend.Gpu(), &output);
    }
    if (renderer) pl_renderer_destroy(&renderer);
    CloseDescriptor(descriptor);
    vaDestroySurfaces(vaDisplay, &surface, 1);
  }
  vaTerminate(vaDisplay); close(drmFd); wl_display_disconnect(wayland);
  std::cout << "Teardown success: yes\n";
  return 0;
}
