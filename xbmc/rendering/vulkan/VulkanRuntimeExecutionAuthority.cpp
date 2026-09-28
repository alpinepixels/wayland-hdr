#include "VulkanRuntimeExecutionAuthority.h"

#include "VulkanRuntimeBundle.h"

#include <cassert>
#include <limits>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
VulkanRuntimeExecutionAuthority::Record::Record(
    std::shared_ptr<VulkanRuntimeBundle> runtime, uint64_t authorityGeneration) noexcept
  : m_runtime(std::move(runtime)),
    m_owner(m_runtime ? m_runtime->OwnerInstanceIdentity()
                      : KODI::VIDEO::OutputOwnerInstanceIdentity{}),
    m_runtimeGeneration(m_runtime ? m_runtime->Generation() : 0),
    m_authorityGeneration(authorityGeneration),
    m_executionContext(m_runtime && m_runtime->Foundation()
                           ? m_runtime->Foundation()->Device().ExecutionContext()
                           : GraphicsExecutionContextIdentity{}),
    m_outputPolicyValid(m_runtime && m_runtime->OutputPolicy() &&
                        m_runtime->OutputPolicy()->IsValid())
{
  if (m_outputPolicyValid)
  {
    m_outputEncoding = m_runtime->OutputPolicy()->encoding;
    m_outputPrimaries = m_runtime->OutputPolicy()->outputPrimaries;
  }
}

VulkanRuntimeExecutionAuthority::Lease::~Lease()
{
  Release();
}

VulkanRuntimeExecutionAuthority::Lease::Lease(Lease&& other) noexcept
  : m_record(std::move(other.m_record)), m_route(other.m_route)
{
}

VulkanRuntimeExecutionAuthority::Lease& VulkanRuntimeExecutionAuthority::Lease::operator=(
    Lease&& other) noexcept
{
  if (this != &other)
  {
    Release();
    m_record = std::move(other.m_record);
    m_route = other.m_route;
  }
  return *this;
}

void VulkanRuntimeExecutionAuthority::Lease::Release() noexcept
{
  if (!m_record)
    return;
  const auto previous = m_record->m_leaseCount.fetch_sub(1, std::memory_order_acq_rel);
  assert(previous != 0);
  static_cast<void>(previous);
  m_record.reset();
}

VulkanRuntimeExecutionAuthority::RecordHandle VulkanRuntimeExecutionAuthority::CreateRecord(
    const std::shared_ptr<VulkanRuntimeBundle>& runtime) noexcept
{
  if (!runtime)
    return {};

  try
  {
    std::lock_guard lock(m_mutex);
    if (m_nextAuthorityGeneration == 0 ||
        m_nextAuthorityGeneration == std::numeric_limits<uint64_t>::max())
      return {};
    return RecordHandle{new Record{runtime, m_nextAuthorityGeneration++}};
  }
  catch (...)
  {
    return {};
  }
}

void VulkanRuntimeExecutionAuthority::PublishActive(RecordHandle record) noexcept
{
  std::lock_guard lock(m_mutex);
  m_active = std::move(record);
}

void VulkanRuntimeExecutionAuthority::PublishActiveAndClearCandidate(RecordHandle record) noexcept
{
  std::lock_guard lock(m_mutex);
  m_candidate.reset();
  m_active = std::move(record);
}

void VulkanRuntimeExecutionAuthority::PublishCandidate(RecordHandle record) noexcept
{
  std::lock_guard lock(m_mutex);
  m_candidate = std::move(record);
}

void VulkanRuntimeExecutionAuthority::ClearActive(const RecordHandle& expected) noexcept
{
  std::lock_guard lock(m_mutex);
  if (!expected || m_active == expected)
    m_active.reset();
}

void VulkanRuntimeExecutionAuthority::ClearCandidate(const RecordHandle& expected) noexcept
{
  std::lock_guard lock(m_mutex);
  if (!expected || m_candidate == expected)
    m_candidate.reset();
}

void VulkanRuntimeExecutionAuthority::ClearAll() noexcept
{
  std::lock_guard lock(m_mutex);
  m_candidate.reset();
  m_active.reset();
}

VulkanRuntimeExecutionAuthority::Lease VulkanRuntimeExecutionAuthority::Pin(
    RecordHandle record, Route route) noexcept
{
  if (!record)
    return {};
  uint64_t count = record->m_leaseCount.load(std::memory_order_relaxed);
  while (count != std::numeric_limits<uint64_t>::max())
  {
    if (record->m_leaseCount.compare_exchange_weak(count, count + 1,
                                                   std::memory_order_acq_rel,
                                                   std::memory_order_relaxed))
      return Lease{std::move(record), route};
  }
  return {};
}

VulkanRuntimeExecutionAuthority::Lease VulkanRuntimeExecutionAuthority::AcquireForOutput(
    const KODI::VIDEO::VideoOutputColorState& output) const noexcept
{
  std::lock_guard lock(m_mutex);
  if (m_candidate && MatchesOutput(*m_candidate, output))
    return Pin(m_candidate, Route::STAGED_CANDIDATE);
  if (m_active && MatchesOutput(*m_active, output))
    return Pin(m_active, Route::ACTIVE);
  return {};
}

VulkanRuntimeExecutionAuthority::Lease VulkanRuntimeExecutionAuthority::AcquireActive() const noexcept
{
  std::lock_guard lock(m_mutex);
  if (!m_active || !m_active->Runtime())
    return {};
  return Pin(m_active, Route::ACTIVE);
}

VulkanRuntimeExecutionAuthority::Lease
VulkanRuntimeExecutionAuthority::AcquireCandidate() const noexcept
{
  std::lock_guard lock(m_mutex);
  if (!m_candidate || !m_candidate->Runtime())
    return {};
  return Pin(m_candidate, Route::STAGED_CANDIDATE);
}

bool VulkanRuntimeExecutionAuthority::IsCurrent(
    const Lease& lease, const KODI::VIDEO::VideoOutputColorState& output) const noexcept
{
  if (!lease.m_record || !lease.m_record->Runtime() ||
      !lease.m_record->OwnerIdentity().IsValid() ||
      lease.m_record->RuntimeGeneration() == 0 || !lease.m_record->ExecutionContext().IsValid() ||
      !MatchesOutput(*lease.m_record, output))
    return false;

  std::lock_guard lock(m_mutex);
  if (lease.m_route == Route::STAGED_CANDIDATE)
    return m_candidate == lease.m_record || m_active == lease.m_record;
  return m_active == lease.m_record;
}

bool VulkanRuntimeExecutionAuthority::MatchesOutput(
    const Record& record,
    const KODI::VIDEO::VideoOutputColorState& output) noexcept
{
  using namespace KODI::VIDEO;
  if (!IsVideoColorOutputStateValid(output) || !record.HasOutputPolicy() ||
      output.renderTarget.mode != VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT)
    return false;

  switch (output.encoding)
  {
    case OutputEncoding::SDR_BT709:
      return output.mode == VideoOutputMode::SDR &&
             record.OutputEncoding() == OutputSurfaceEncoding::SDR &&
             record.OutputPrimaries() == OutputColorPrimaries::BT709;
    case OutputEncoding::PQ_BT2020:
      return output.mode == VideoOutputMode::HDR_PQ &&
             record.OutputEncoding() == OutputSurfaceEncoding::PQ &&
             record.OutputPrimaries() == OutputColorPrimaries::BT2020;
    case OutputEncoding::HLG_BT2020:
    case OutputEncoding::NATIVE_DOLBY_VISION:
    case OutputEncoding::INVALID:
      return false;
  }
  return false;
}
} // namespace KODI::RENDERING::VULKAN
