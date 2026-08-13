/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "LibplaceboRenderTarget.h"

#include <algorithm>

namespace KODI::VIDEO::LIBPLACEBO
{
LibplaceboRenderTargetBorrow::LibplaceboRenderTargetBorrow(LibplaceboRenderTargetResource& resource,
                                                           LibplaceboRenderTargetView view)
  : m_resource(&resource),
    m_view(std::move(view))
{
}
LibplaceboRenderTargetBorrow::LibplaceboRenderTargetBorrow(
    LibplaceboRenderTargetBorrow&& other) noexcept
  : m_resource(other.m_resource),
    m_view(other.m_view)
{
  other.m_resource = nullptr;
}
LibplaceboRenderTargetBorrow& LibplaceboRenderTargetBorrow::operator=(
    LibplaceboRenderTargetBorrow&& other) noexcept
{
  if (this != &other)
  {
    Reset();
    m_resource = other.m_resource;
    m_view = other.m_view;
    other.m_resource = nullptr;
  }
  return *this;
}
LibplaceboRenderTargetBorrow::~LibplaceboRenderTargetBorrow()
{
  Reset();
}
void LibplaceboRenderTargetBorrow::Reset()
{
  if (m_resource)
    m_resource->ReleaseBorrow();
  m_resource = nullptr;
  m_view = {};
}

std::optional<LibplaceboRenderTargetBorrow> LibplaceboRenderTargetResource::Borrow()
{
  if (m_lifecycle != LibplaceboRenderTargetLifecycle::ACTIVE || m_texture == nullptr)
    return std::nullopt;
  ++m_borrows;
  return LibplaceboRenderTargetBorrow{*this, {m_descriptor, m_texture}};
}
LibplaceboRenderTargetStatus LibplaceboRenderTargetResource::RequestRetirement()
{
  if (m_lifecycle == LibplaceboRenderTargetLifecycle::TERMINAL)
    return LibplaceboRenderTargetStatus::INVALID_STATE;
  m_retirementRequested = true;
  m_lifecycle = LibplaceboRenderTargetLifecycle::RETIRING;
  return m_borrows || OutstandingUseCount() ? LibplaceboRenderTargetStatus::PENDING_BORROW
                                             : LibplaceboRenderTargetStatus::SUCCESS;
}
LibplaceboRenderTargetStatus LibplaceboRenderTargetResource::Retire(
    const LibplaceboBackendSnapshot& backend, void (*destroy)(pl_gpu, pl_tex*))
{
  if (!backend.IsReady() || backend.executionContext != m_descriptor.identity.executionContext)
    return LibplaceboRenderTargetStatus::STALE_CONTEXT;
  if (m_lifecycle != LibplaceboRenderTargetLifecycle::RETIRING || !m_retirementRequested)
    return LibplaceboRenderTargetStatus::INVALID_STATE;
  if (m_borrows || OutstandingUseCount())
    return LibplaceboRenderTargetStatus::PENDING_BORROW;
  if (!destroy)
    return LibplaceboRenderTargetStatus::BACKEND_OR_DEVICE_LOST;
  if (m_texture)
    destroy(backend.gpu, &m_texture);
  if (m_texture)
    return LibplaceboRenderTargetStatus::BACKEND_OR_DEVICE_LOST;
  m_lifecycle = LibplaceboRenderTargetLifecycle::TERMINAL;
  return LibplaceboRenderTargetStatus::SUCCESS;
}
void LibplaceboRenderTargetResource::ReleaseBorrow()
{
  if (m_borrows)
    --m_borrows;
}
uint32_t LibplaceboRenderTargetResource::OutstandingUseCount() const
{
  return static_cast<uint32_t>(std::count_if(
      m_outstandingWork.begin(), m_outstandingWork.end(), [](const auto& work)
      { return work.state != RendererCompletionState::COMPLETE; }));
}
LibplaceboRenderTargetStatus LibplaceboRenderTargetResource::RegisterWork(
    const RendererWorkIdentity& work, const GraphicsExecutionContextIdentity& context)
{
  if (!work.IsValid() || context != m_descriptor.identity.executionContext)
    return LibplaceboRenderTargetStatus::STALE_CONTEXT;
  if (m_lifecycle != LibplaceboRenderTargetLifecycle::ACTIVE)
    return LibplaceboRenderTargetStatus::INVALID_STATE;
  if (std::any_of(m_outstandingWork.begin(), m_outstandingWork.end(),
                  [&work](const auto& value) { return value.work == work; }))
    return LibplaceboRenderTargetStatus::INVALID_STATE;
  m_outstandingWork.push_back({context, work, RendererCompletionState::PENDING});
  return LibplaceboRenderTargetStatus::SUCCESS;
}
LibplaceboRenderTargetStatus LibplaceboRenderTargetResource::CancelWork(
    const RendererWorkIdentity& work, const GraphicsExecutionContextIdentity& context)
{
  if (context != m_descriptor.identity.executionContext)
    return LibplaceboRenderTargetStatus::STALE_CONTEXT;
  const auto item = std::find_if(m_outstandingWork.begin(), m_outstandingWork.end(),
                                 [&work](const auto& value) { return value.work == work; });
  if (item == m_outstandingWork.end())
    return LibplaceboRenderTargetStatus::STALE_TARGET;
  if (item->state != RendererCompletionState::PENDING)
    return LibplaceboRenderTargetStatus::INVALID_STATE;
  m_outstandingWork.erase(item);
  return LibplaceboRenderTargetStatus::SUCCESS;
}
LibplaceboRenderTargetStatus LibplaceboRenderTargetResource::ReconcileWork(
    const RendererCompletionToken& completion)
{
  if (!completion.IsValid() || completion.executionContext != m_descriptor.identity.executionContext)
    return LibplaceboRenderTargetStatus::STALE_CONTEXT;
  const auto item = std::find_if(m_outstandingWork.begin(), m_outstandingWork.end(),
                                 [&completion](const auto& value)
                                 { return value.work == completion.work; });
  if (item == m_outstandingWork.end())
    return LibplaceboRenderTargetStatus::STALE_TARGET;
  if (item->state == RendererCompletionState::COMPLETE)
    return LibplaceboRenderTargetStatus::INVALID_STATE;
  if (completion.state == RendererCompletionState::COMPLETE)
  {
    *item = completion;
    return LibplaceboRenderTargetStatus::SUCCESS;
  }
  return completion.state == RendererCompletionState::PENDING
             ? LibplaceboRenderTargetStatus::PENDING_BORROW
             : LibplaceboRenderTargetStatus::BACKEND_OR_DEVICE_LOST;
}
} // namespace KODI::VIDEO::LIBPLACEBO
