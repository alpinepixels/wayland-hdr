#include "VulkanDecodedPicture.h"

extern "C"
{
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_vulkan.h>
#include <libavutil/pixfmt.h>
}

#include <new>
#include <utility>

namespace KODI::RENDERING::VULKAN::DECODE
{
std::shared_ptr<VulkanDecodedPicture> VulkanDecodedPicture::Retain(const AVFrame* frame,
                                                                  const char** failureReason)
{
  if (failureReason)
    *failureReason = nullptr;
  if (!frame)
  {
    if (failureReason)
      *failureReason = "frame_missing";
    return {};
  }
  if (frame->format != AV_PIX_FMT_VULKAN)
  {
    if (failureReason)
      *failureReason = "frame_format_not_vulkan";
    return {};
  }
  if (!frame->hw_frames_ctx)
  {
    if (failureReason)
      *failureReason = "hw_frames_context_missing";
    return {};
  }
  if (!frame->data[0])
  {
    if (failureReason)
      *failureReason = "vulkan_frame_data_missing";
    return {};
  }
  if (!frame->hw_frames_ctx->data)
  {
    if (failureReason)
      *failureReason = "hw_frames_context_data_missing";
    return {};
  }
  auto* frames = reinterpret_cast<AVHWFramesContext*>(frame->hw_frames_ctx->data);
  if (!frames->hwctx)
  {
    if (failureReason)
      *failureReason = "vulkan_frames_context_missing";
    return {};
  }
  AVFrame* retained = av_frame_clone(frame);
  if (!retained)
  {
    if (failureReason)
      *failureReason = "av_frame_clone_failed";
    return {};
  }
  auto picture =
      std::shared_ptr<VulkanDecodedPicture>(new (std::nothrow) VulkanDecodedPicture(retained));
  if (!picture)
  {
    av_frame_free(&retained);
    if (failureReason)
      *failureReason = "picture_owner_allocation_failed";
  }
  else if (picture->m_images.empty())
  {
    picture.reset();
    if (failureReason)
      *failureReason = "vulkan_frame_has_no_images";
  }
  return picture;
}

VulkanDecodedPicture::VulkanDecodedPicture(AVFrame* frame) : m_frame(frame)
{
  auto* frames = reinterpret_cast<AVHWFramesContext*>(m_frame->hw_frames_ctx->data);
  auto* vkFrames = static_cast<AVVulkanFramesContext*>(frames->hwctx);
  auto* vkFrame = reinterpret_cast<AVVkFrame*>(m_frame->data[0]);
  for (int i = 0; i < AV_NUM_DATA_POINTERS && vkFrame->img[i] != VK_NULL_HANDLE; ++i)
  {
    m_images.push_back({vkFrame->img[i], vkFrames->format[i], vkFrame->sem[i], vkFrame->mem[i],
                        vkFrame->offset[i]});
  }
  if (m_images.size() == 1)
    m_organization = VulkanImageOrganization::SINGLE_VKIMAGE;
  else if (m_images.size() > 1)
    m_organization = VulkanImageOrganization::SEPARATE_PLANE_IMAGES;
}

VulkanDecodedPicture::SubmissionStateGuard::SubmissionStateGuard(
    std::shared_ptr<VulkanDecodedPicture> owner)
  : m_owner(std::move(owner))
{
  auto* frame = m_owner->m_frame;
  m_frames = reinterpret_cast<AVHWFramesContext*>(frame->hw_frames_ctx->data);
  m_vkFrames = static_cast<AVVulkanFramesContext*>(m_frames->hwctx);
  m_vkFrame = reinterpret_cast<AVVkFrame*>(frame->data[0]);
  m_states.reserve(m_owner->m_images.size());
  m_vkFrames->lock_frame(m_frames, m_vkFrame);
  m_locked = true;
  for (std::size_t i = 0; i < m_owner->m_images.size(); ++i)
    m_states.push_back({m_vkFrame->layout[i], m_vkFrame->access[i], m_vkFrame->queue_family[i],
                        m_vkFrame->sem_value[i]});
}

VulkanDecodedPicture::SubmissionStateGuard::SubmissionStateGuard(
    SubmissionStateGuard&& other) noexcept
  : m_owner(std::move(other.m_owner)),
    m_frames(other.m_frames),
    m_vkFrames(other.m_vkFrames),
    m_vkFrame(other.m_vkFrame),
    m_states(std::move(other.m_states)),
    m_locked(std::exchange(other.m_locked, false))
{
}

VulkanDecodedPicture::SubmissionStateGuard& VulkanDecodedPicture::SubmissionStateGuard::operator=(
    SubmissionStateGuard&& other) noexcept
{
  if (this != &other)
  {
    Unlock();
    m_owner = std::move(other.m_owner);
    m_frames = other.m_frames;
    m_vkFrames = other.m_vkFrames;
    m_vkFrame = other.m_vkFrame;
    m_states = std::move(other.m_states);
    m_locked = std::exchange(other.m_locked, false);
  }
  return *this;
}

VulkanDecodedPicture::SubmissionStateGuard::~SubmissionStateGuard()
{
  Unlock();
}

void VulkanDecodedPicture::SubmissionStateGuard::Commit() noexcept
{
  if (!m_locked)
    return;
  for (std::size_t i = 0; i < m_states.size(); ++i)
  {
    m_vkFrame->layout[i] = m_states[i].layout;
    m_vkFrame->access[i] = m_states[i].access;
    m_vkFrame->queue_family[i] = m_states[i].queueFamily;
    m_vkFrame->sem_value[i] = m_states[i].timelineValue;
  }
  Unlock();
}

void VulkanDecodedPicture::SubmissionStateGuard::Unlock() noexcept
{
  if (m_locked)
  {
    m_vkFrames->unlock_frame(m_frames, m_vkFrame);
    m_locked = false;
  }
}

std::unique_ptr<VulkanDecodedPicture::SubmissionStateGuard> VulkanDecodedPicture::
    AcquireSubmissionState()
{
  auto* frames = reinterpret_cast<AVHWFramesContext*>(m_frame->hw_frames_ctx->data);
  auto* vkFrames = static_cast<AVVulkanFramesContext*>(frames->hwctx);
  if (!vkFrames->lock_frame || !vkFrames->unlock_frame)
    return {};
  return std::unique_ptr<SubmissionStateGuard>(new SubmissionStateGuard(shared_from_this()));
}

VulkanDecodedPicture::~VulkanDecodedPicture()
{
  av_frame_free(&m_frame);
}

int VulkanDecodedPicture::CodedWidth() const noexcept
{
  auto* frames = reinterpret_cast<AVHWFramesContext*>(m_frame->hw_frames_ctx->data);
  return frames->width;
}

int VulkanDecodedPicture::CodedHeight() const noexcept
{
  auto* frames = reinterpret_cast<AVHWFramesContext*>(m_frame->hw_frames_ctx->data);
  return frames->height;
}
} // namespace KODI::RENDERING::VULKAN::DECODE
