#pragma once

extern "C"
{
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_vulkan.h>
}
#include <memory>
#include <vector>

#include <vulkan/vulkan.h>

namespace KODI::RENDERING::VULKAN::DECODE
{
enum class VulkanImageOrganization
{
  SINGLE_VKIMAGE,
  SEPARATE_PLANE_IMAGES,
  UNKNOWN
};

struct VulkanImageSynchronizationState
{
  VkImageLayout layout{VK_IMAGE_LAYOUT_UNDEFINED};
  VkAccessFlags2 access{};
  uint32_t queueFamily{VK_QUEUE_FAMILY_IGNORED};
  uint64_t timelineValue{};
};

struct VulkanDecodedImageState
{
  VkImage image{VK_NULL_HANDLE};
  VkFormat format{VK_FORMAT_UNDEFINED};
  VkSemaphore timelineSemaphore{VK_NULL_HANDLE};
  VkDeviceMemory memory{VK_NULL_HANDLE};
  ptrdiff_t memoryOffset{};
};

// Owns an AVFrame reference. Vulkan handles below are borrowed from that frame
// and remain valid only while this object (or another AVFrame reference) lives.
class VulkanDecodedPicture : public std::enable_shared_from_this<VulkanDecodedPicture>
{
public:
  class SubmissionStateGuard
  {
  public:
    SubmissionStateGuard(const SubmissionStateGuard&) = delete;
    SubmissionStateGuard& operator=(const SubmissionStateGuard&) = delete;
    SubmissionStateGuard(SubmissionStateGuard&& other) noexcept;
    SubmissionStateGuard& operator=(SubmissionStateGuard&& other) noexcept;
    ~SubmissionStateGuard();

    [[nodiscard]] std::vector<VulkanImageSynchronizationState>& States() noexcept
    {
      return m_states;
    }
    // Writes every image's updated timeline/layout state back to AVVkFrame,
    // then releases the FFmpeg frame lock. Uncommitted guards only unlock.
    void Commit() noexcept;

  private:
    friend class VulkanDecodedPicture;
    explicit SubmissionStateGuard(std::shared_ptr<VulkanDecodedPicture> owner);
    void Unlock() noexcept;

    std::shared_ptr<VulkanDecodedPicture> m_owner;
    AVHWFramesContext* m_frames{};
    AVVulkanFramesContext* m_vkFrames{};
    AVVkFrame* m_vkFrame{};
    std::vector<VulkanImageSynchronizationState> m_states;
    bool m_locked{};
  };

  static std::shared_ptr<VulkanDecodedPicture> Retain(const AVFrame* frame,
                                                      const char** failureReason = nullptr);
  ~VulkanDecodedPicture();
  VulkanDecodedPicture(const VulkanDecodedPicture&) = delete;
  VulkanDecodedPicture& operator=(const VulkanDecodedPicture&) = delete;

  [[nodiscard]] const AVFrame* Frame() const noexcept { return m_frame; }
  [[nodiscard]] int VisibleWidth() const noexcept { return m_frame->width; }
  [[nodiscard]] int VisibleHeight() const noexcept { return m_frame->height; }
  [[nodiscard]] int CodedWidth() const noexcept;
  [[nodiscard]] int CodedHeight() const noexcept;
  [[nodiscard]] const std::vector<VulkanDecodedImageState>& Images() const noexcept
  {
    return m_images;
  }
  [[nodiscard]] VulkanImageOrganization Organization() const noexcept { return m_organization; }
  [[nodiscard]] std::unique_ptr<SubmissionStateGuard> AcquireSubmissionState();

private:
  explicit VulkanDecodedPicture(AVFrame* frame);
  AVFrame* m_frame{};
  std::vector<VulkanDecodedImageState> m_images;
  VulkanImageOrganization m_organization{VulkanImageOrganization::UNKNOWN};
};
} // namespace KODI::RENDERING::VULKAN::DECODE
