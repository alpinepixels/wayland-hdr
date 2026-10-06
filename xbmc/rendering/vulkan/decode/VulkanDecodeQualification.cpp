/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VulkanDecodeQualification.h"

#include "rendering/vulkan/VulkanBackendLease.h"
#include "VulkanDecodeBridge.h"
#include "utils/log.h"

#include <atomic>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>

namespace KODI::RENDERING::VULKAN::DECODE
{
namespace
{
std::atomic_flag qualificationStarted = ATOMIC_FLAG_INIT;

const char* StatusName(VulkanLiveQualificationStatus status) noexcept
{
  switch (status)
  {
    case VulkanLiveQualificationStatus::SUCCESS: return "PASS";
    case VulkanLiveQualificationStatus::LEASE_UNAVAILABLE: return "LEASE_UNAVAILABLE";
    case VulkanLiveQualificationStatus::BACKEND_INVALID: return "BACKEND_INVALID";
    case VulkanLiveQualificationStatus::FEATURE_SNAPSHOT_UNAVAILABLE:
      return "FEATURE_SNAPSHOT_UNAVAILABLE";
    case VulkanLiveQualificationStatus::INVALID_QUEUE_FAMILY: return "INVALID_QUEUE_FAMILY";
    case VulkanLiveQualificationStatus::FFMPEG_CONTEXT_ALLOCATION_FAILED:
      return "FFMPEG_CONTEXT_ALLOCATION_FAILED";
    case VulkanLiveQualificationStatus::FFMPEG_DEVICE_INITIALIZATION_FAILED:
      return "FFMPEG_DEVICE_INITIALIZATION_FAILED";
    case VulkanLiveQualificationStatus::QUEUE_AUTHORITY_CALLBACK_FAILED:
      return "QUEUE_AUTHORITY_CALLBACK_FAILED";
    case VulkanLiveQualificationStatus::CANONICAL_DEVICE_CHANGED:
      return "CANONICAL_DEVICE_CHANGED";
  }
  return "UNKNOWN";
}

std::string DesktopLogPath()
{
  const char* home = std::getenv("HOME");
  if (!home || !*home)
    return {};
  const std::time_t now = std::time(nullptr);
  std::tm localTime{};
  if (localtime_r(&now, &localTime) == nullptr)
    return {};
  std::ostringstream path;
  path << home << "/Desktop/VD1Q-live-qualification-" << std::put_time(&localTime, "%Y%m%d-%H%M%S")
       << ".log";
  return path.str();
}

std::string FormatEvidence(const VulkanLiveQualificationEvidence& evidence,
                           const std::string& leaseError)
{
  std::ostringstream out;
  out << "VD1Q: BEGIN\n";
  if (!leaseError.empty())
  {
    out << "VD1Q: FAIL stage=backend-lease cause=" << leaseError << '\n';
    return out.str();
  }
  out << "foundation identity: " << evidence.foundationIdentity.contextGeneration << '\n'
      << "VkInstance: " << evidence.instance << '\n'
      << "VkPhysicalDevice: " << evidence.physicalDevice << '\n'
      << "VkDevice: " << evidence.device << '\n'
      << "Vulkan API version: " << VK_VERSION_MAJOR(evidence.apiVersion) << '.'
      << VK_VERSION_MINOR(evidence.apiVersion) << '.' << VK_VERSION_PATCH(evidence.apiVersion)
      << '\n'
      << "enabled instance extension count: " << evidence.enabledInstanceExtensionCount << '\n'
      << "enabled device extension count: " << evidence.enabledDeviceExtensionCount << '\n';
  for (const auto& family : evidence.queueFamilies)
    out << "Kodi queue family " << family.familyIndex << " physical queue count: "
        << family.queueCount << " created queue count: " << family.createdQueueCount
        << " flags: 0x" << std::hex << static_cast<uint32_t>(family.queueFlags) << std::dec
        << " video operations: UNKNOWN\n";
  out << "backend lease: PASS\n"
      << "FFmpeg AVHWDeviceContext allocation: "
      << (evidence.ffmpegContextAllocated ? "PASS" : "FAIL") << '\n'
      << "FFmpeg external Vulkan device initialization: "
      << (evidence.ffmpegInitialized ? "PASS" : "FAIL") << '\n';
  for (const auto& family : evidence.ffmpegQueueFamilies)
    out << "FFmpeg queue family " << family.familyIndex << " num="
        << family.createdQueueCount << " flags: 0x" << std::hex
        << static_cast<uint32_t>(family.queueFlags) << std::dec << '\n';
  out << "queue callback lock: callback entered: " << (evidence.callbackRoute.lockEntered ? "YES" : "NO")
      << " canonical authority invoked: "
      << (evidence.callbackRoute.lockAuthorityCalls == 1 ? "YES" : "NO") << " family="
      << evidence.callbackRoute.lockFamily << " index=" << evidence.callbackRoute.lockIndex << '\n'
      << "queue callback unlock: callback entered: "
      << (evidence.callbackRoute.unlockEntered ? "YES" : "NO")
      << " canonical authority invoked: "
      << (evidence.callbackRoute.unlockAuthorityCalls == 1 ? "YES" : "NO") << " family="
      << evidence.callbackRoute.unlockFamily << " index=" << evidence.callbackRoute.unlockIndex << '\n'
      << "FFmpeg queue callbacks -> VulkanQueueAuthority: "
      << (evidence.queueCallbacksRouted ? "PASS" : "FAIL") << '\n'
      << "AcquireDeviceRef: " << (evidence.acquiredDeviceRef ? "PASS" : "FAIL") << '\n'
      << "device reference released: " << (evidence.releasedDeviceRef ? "PASS" : "FAIL") << '\n'
      << "bridge teardown: " << (evidence.bridgeTeardownComplete ? "PASS" : "FAIL") << '\n'
      << "VkInstance preserved: " << (evidence.instancePreserved ? "PASS" : "FAIL") << '\n'
      << "VkPhysicalDevice preserved: "
      << (evidence.physicalDevicePreserved ? "PASS" : "FAIL") << '\n'
      << "VkDevice preserved: " << (evidence.devicePreserved ? "PASS" : "FAIL") << '\n'
      << "foundation identity preserved: "
      << (evidence.foundationIdentityPreserved ? "PASS" : "FAIL") << '\n'
      << "queue authority remains open: " << (evidence.queueAuthorityOpen ? "PASS" : "FAIL")
      << '\n'
      << "queue remains usable: " << (evidence.queueUsable ? "PASS" : "FAIL") << '\n'
      << "queue release completed: " << (evidence.queueReleased ? "PASS" : "FAIL") << '\n';
  if (evidence.status == VulkanLiveQualificationStatus::SUCCESS)
    out << "VD1Q: PASS\n";
  else
    out << "VD1Q: FAIL stage=" << StatusName(evidence.status) << " cause=" << evidence.diagnostic
        << '\n';
  return out.str();
}
} // namespace

void RunVulkanDecodeQualificationIfRequested(
    const std::shared_ptr<VulkanRuntimeFoundation>& foundation) noexcept
{
  const char* const requested = std::getenv("KODI_VULKAN_DECODE_QUALIFY");
  if (!requested || std::string_view(requested) != "1" ||
      qualificationStarted.test_and_set(std::memory_order_acq_rel))
    return;

  std::string leaseError;
  auto lease = VulkanBackendLease::Acquire(foundation, leaseError);
  VulkanLiveQualificationEvidence evidence;
  if (lease)
    evidence = VulkanDecodeBridge::QualifyLiveLease(*lease);
  else
  {
    evidence.status = VulkanLiveQualificationStatus::LEASE_UNAVAILABLE;
    evidence.diagnostic = leaseError;
  }
  const auto report = FormatEvidence(evidence, leaseError);
  CLog::Log(evidence.status == VulkanLiveQualificationStatus::SUCCESS ? LOGINFO : LOGERROR,
            "{}", report);
  const auto path = DesktopLogPath();
  if (path.empty())
  {
    CLog::Log(LOGERROR, "VD1Q: could not resolve Desktop log path");
    return;
  }
  std::ofstream output(path, std::ios::out | std::ios::trunc);
  if (!output)
  {
    CLog::Log(LOGERROR, "VD1Q: could not write qualification log to {}", path);
    return;
  }
  output << report;
  output.close();
  CLog::Log(LOGINFO, "VD1Q: qualification evidence saved to {}", path);
}
} // namespace KODI::RENDERING::VULKAN::DECODE
