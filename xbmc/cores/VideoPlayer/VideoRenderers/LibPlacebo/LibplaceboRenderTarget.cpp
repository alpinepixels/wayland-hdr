/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "LibplaceboRenderTarget.h"

#include <algorithm>

namespace KODI::VIDEO::LIBPLACEBO
{
LibplaceboRenderTargetResource::~LibplaceboRenderTargetResource()
{
  if (m_texture && m_physical)
    m_physical->Destroy(m_texture);
}

namespace
{
bool SamePresentationIdentity(const VideoPictureIdentity& left, const VideoPictureIdentity& right)
{
  return left.epoch == right.epoch && left.sequence == right.sequence &&
         left.timelineGeneration == right.timelineGeneration;
}
} // namespace

bool TargetRenderUseRecord::IsExactFor(const RendererWorkIdentity& expectedWork,
                                       const RenderTargetContentIdentity& expectedContent,
                                       const VideoPictureIdentity& expectedPresentation,
                                       const GraphicsExecutionContextIdentity& context) const
{
  return work == expectedWork && content == expectedContent &&
         SamePresentationIdentity(presentation, expectedPresentation) &&
         completion.executionContext == context && completion.work == expectedWork;
}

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
bool LibplaceboRenderTargetResource::IsCurrentPresentableContent(
    const VideoPictureIdentity& presentation,
    const RenderTargetContentIdentity& content,
    const GraphicsExecutionContextIdentity& context) const
{
  return context == m_descriptor.identity.executionContext && m_content &&
         m_content->identity == content &&
         SamePresentationIdentity(m_content->presentation, presentation) &&
         m_content->IsPresentable();
}
LibplaceboRenderTargetStatus LibplaceboRenderTargetResource::RequestRetirement()
{
  if (m_lifecycle == LibplaceboRenderTargetLifecycle::TERMINAL)
    return LibplaceboRenderTargetStatus::INVALID_STATE;
  m_retirementRequested = true;
  m_lifecycle = LibplaceboRenderTargetLifecycle::RETIRING;

  // A successfully presented image remains retained so Kodi can draw the
  // same CURRENT frame again on later display refreshes (pause, frame-rate
  // conversion, GUI-only refreshes). Retirement is the terminal boundary for
  // that retained logical content, so discard it here once no presentation
  // reservation is in flight. Historical GPU uses remain independently
  // tracked by m_outstandingWork/m_presenterUses until exact completion.
  if (m_content && m_content->lifecycle == RenderTargetContentLifecycle::PRESENTABLE)
  {
    m_content.reset();
    PruneCompletedRenderUses();
  }
  if (m_content)
    return LibplaceboRenderTargetStatus::PENDING_CONTENT;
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
  if (m_content)
    return LibplaceboRenderTargetStatus::PENDING_CONTENT;
  if (m_borrows || OutstandingUseCount())
    return LibplaceboRenderTargetStatus::PENDING_BORROW;
  if (!destroy && !m_physical)
    return LibplaceboRenderTargetStatus::BACKEND_OR_DEVICE_LOST;
  if (m_texture)
  {
    if (m_physical)
      m_physical->Destroy(m_texture);
    else
      destroy(backend.gpu, &m_texture);
  }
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
  return static_cast<uint32_t>(
      std::count_if(m_outstandingWork.begin(), m_outstandingWork.end(), [](const auto& work)
                    { return work.completion.state != RendererCompletionState::COMPLETE; }) +
      std::count_if(m_presenterUses.begin(), m_presenterUses.end(), [](const auto& use)
                    { return use.physicalCompletion != RendererCompletionState::COMPLETE; }));
}
uint32_t LibplaceboRenderTargetResource::PendingPresenterUseCount() const
{
  return static_cast<uint32_t>(
      std::count_if(m_presenterUses.begin(), m_presenterUses.end(), [](const auto& use)
                    { return use.physicalCompletion != RendererCompletionState::COMPLETE; }));
}
LibplaceboRenderTargetStatus LibplaceboRenderTargetResource::RegisterWork(
    const RendererWorkIdentity& work, const GraphicsExecutionContextIdentity& context)
{
  return RegisterWork(work, {}, {}, context);
}
LibplaceboRenderTargetStatus LibplaceboRenderTargetResource::RegisterWork(
    const RendererWorkIdentity& work,
    const RenderTargetContentIdentity& content,
    const VideoPictureIdentity& presentation,
    const GraphicsExecutionContextIdentity& context)
{
  if (!work.IsValid() || context != m_descriptor.identity.executionContext)
    return LibplaceboRenderTargetStatus::STALE_CONTEXT;
  if (m_lifecycle != LibplaceboRenderTargetLifecycle::ACTIVE)
    return LibplaceboRenderTargetStatus::INVALID_STATE;
  if (std::any_of(m_outstandingWork.begin(), m_outstandingWork.end(),
                  [&work](const auto& value) { return value.work == work; }))
    return LibplaceboRenderTargetStatus::INVALID_STATE;
  if (content.IsValid() &&
      (content.target != m_descriptor.identity || content.renderedWork != work ||
       !presentation.IsPresentationAdmissible()))
    return LibplaceboRenderTargetStatus::STALE_CONTENT;
  m_outstandingWork.push_back(
      {work, content, presentation, {context, work, RendererCompletionState::PENDING}});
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
  if (item->completion.state != RendererCompletionState::PENDING)
    return LibplaceboRenderTargetStatus::INVALID_STATE;
  m_outstandingWork.erase(item);
  return LibplaceboRenderTargetStatus::SUCCESS;
}
LibplaceboRenderTargetStatus LibplaceboRenderTargetResource::ReconcileWork(
    const RendererCompletionToken& completion)
{
  if (!completion.IsValid() ||
      completion.executionContext != m_descriptor.identity.executionContext)
    return LibplaceboRenderTargetStatus::STALE_CONTEXT;
  const auto item =
      std::find_if(m_outstandingWork.begin(), m_outstandingWork.end(),
                   [&completion](const auto& value) { return value.work == completion.work; });
  if (item == m_outstandingWork.end())
    return LibplaceboRenderTargetStatus::STALE_TARGET;
  if (item->completion.state == RendererCompletionState::COMPLETE)
    return LibplaceboRenderTargetStatus::INVALID_STATE;
  if (completion.state == RendererCompletionState::COMPLETE)
  {
    item->completion = completion;
    if (m_content && m_content->identity.renderedWork == completion.work)
      m_content->physicalCompletion = RendererCompletionState::COMPLETE;
    PruneCompletedRenderUses();
    return LibplaceboRenderTargetStatus::SUCCESS;
  }
  return completion.state == RendererCompletionState::PENDING
             ? LibplaceboRenderTargetStatus::PENDING_BORROW
             : LibplaceboRenderTargetStatus::BACKEND_OR_DEVICE_LOST;
}

LibplaceboRenderTargetStatus LibplaceboRenderTargetResource::ReserveContent(
    const RenderTargetContentIdentity& content,
    const VideoPictureIdentity& presentation,
    const GraphicsExecutionContextIdentity& context)
{
  if (!content.IsValid() || !presentation.IsPresentationAdmissible() ||
      content.target != m_descriptor.identity || context != m_descriptor.identity.executionContext)
    return LibplaceboRenderTargetStatus::STALE_CONTEXT;
  if (m_lifecycle != LibplaceboRenderTargetLifecycle::ACTIVE)
    return LibplaceboRenderTargetStatus::INVALID_STATE;
  if (m_content)
  {
    // PRESENTABLE content is retained for repeated display presentation, not
    // consumed by the first draw. A new render is the replacement boundary.
    // Sequential OpenGL command ordering already made this overwrite legal
    // while historical presentation/render completions were pending; those
    // exact historical uses remain tracked independently after replacement.
    if (m_content->lifecycle != RenderTargetContentLifecycle::PRESENTABLE)
      return LibplaceboRenderTargetStatus::CONTENT_BUSY;
    m_content.reset();
    PruneCompletedRenderUses();
  }
  m_content = {{content, presentation, RendererCompletionState::PENDING,
                RenderTargetContentLifecycle::PROVISIONAL}};
  return LibplaceboRenderTargetStatus::SUCCESS;
}

LibplaceboRenderTargetStatus LibplaceboRenderTargetResource::CommitContent(
    const RenderTargetContentIdentity& content, const GraphicsExecutionContextIdentity& context)
{
  if (context != m_descriptor.identity.executionContext)
    return LibplaceboRenderTargetStatus::STALE_CONTEXT;
  if (!m_content || m_content->identity != content)
    return LibplaceboRenderTargetStatus::STALE_CONTENT;
  if (m_content->lifecycle != RenderTargetContentLifecycle::PROVISIONAL)
    return LibplaceboRenderTargetStatus::INVALID_STATE;
  m_content->lifecycle = RenderTargetContentLifecycle::COMMITTED;
  return LibplaceboRenderTargetStatus::SUCCESS;
}

LibplaceboRenderTargetStatus LibplaceboRenderTargetResource::CancelContent(
    const RenderTargetContentIdentity& content, const GraphicsExecutionContextIdentity& context)
{
  if (context != m_descriptor.identity.executionContext)
    return LibplaceboRenderTargetStatus::STALE_CONTEXT;
  if (!m_content || m_content->identity != content)
    return LibplaceboRenderTargetStatus::STALE_CONTENT;
  if (m_content->lifecycle != RenderTargetContentLifecycle::PROVISIONAL)
    return LibplaceboRenderTargetStatus::INVALID_STATE;
  m_content.reset();
  return LibplaceboRenderTargetStatus::SUCCESS;
}

LibplaceboRenderTargetStatus LibplaceboRenderTargetResource::CancelCommittedContentPreIssue(
    const RenderTargetContentIdentity& content, const GraphicsExecutionContextIdentity& context)
{
  if (context != m_descriptor.identity.executionContext)
    return LibplaceboRenderTargetStatus::STALE_CONTEXT;
  if (!m_content || m_content->identity != content)
    return LibplaceboRenderTargetStatus::STALE_CONTENT;
  if (m_content->lifecycle != RenderTargetContentLifecycle::COMMITTED)
    return LibplaceboRenderTargetStatus::INVALID_STATE;
  if (std::any_of(m_outstandingWork.begin(), m_outstandingWork.end(),
                  [&content](const auto& work) { return work.content == content; }))
    return LibplaceboRenderTargetStatus::PENDING_CONTENT;
  m_content.reset();
  return LibplaceboRenderTargetStatus::SUCCESS;
}

LibplaceboRenderTargetStatus LibplaceboRenderTargetResource::MarkContentSubmission(
    const RenderTargetContentIdentity& content,
    bool submitted,
    const GraphicsExecutionContextIdentity& context)
{
  if (context != m_descriptor.identity.executionContext)
    return LibplaceboRenderTargetStatus::STALE_CONTEXT;
  if (!m_content || m_content->identity != content)
    return LibplaceboRenderTargetStatus::STALE_CONTENT;
  if (m_content->lifecycle != RenderTargetContentLifecycle::COMMITTED)
    return LibplaceboRenderTargetStatus::INVALID_STATE;
  m_content->lifecycle = submitted ? RenderTargetContentLifecycle::PRESENTABLE
                                   : RenderTargetContentLifecycle::FAILED_CONTAINMENT;
  return LibplaceboRenderTargetStatus::SUCCESS;
}

LibplaceboRenderTargetStatus LibplaceboRenderTargetResource::RetireContent(
    const RenderTargetContentIdentity& content, const GraphicsExecutionContextIdentity& context)
{
  if (context != m_descriptor.identity.executionContext)
    return LibplaceboRenderTargetStatus::STALE_CONTEXT;
  if (!m_content || m_content->identity != content)
    return LibplaceboRenderTargetStatus::STALE_CONTENT;
  if (m_content->lifecycle == RenderTargetContentLifecycle::FAILED_CONTAINMENT ||
      m_content->lifecycle == RenderTargetContentLifecycle::COMMITTED ||
      m_content->lifecycle == RenderTargetContentLifecycle::PROVISIONAL)
    return LibplaceboRenderTargetStatus::PENDING_CONTENT;
  const auto work =
      std::find_if(m_outstandingWork.begin(), m_outstandingWork.end(),
                   [&content](const auto& value) { return value.work == content.renderedWork; });
  if (work == m_outstandingWork.end() || work->completion.state != RendererCompletionState::COMPLETE)
    return LibplaceboRenderTargetStatus::PENDING_CONTENT;
  m_content->lifecycle = RenderTargetContentLifecycle::RETIRED;
  m_content.reset();
  PruneCompletedRenderUses();
  return LibplaceboRenderTargetStatus::SUCCESS;
}

bool LibplaceboRenderTargetResource::HasOutstandingRenderUse(
    const RendererWorkIdentity& work,
    const RenderTargetContentIdentity& content,
    const VideoPictureIdentity& presentation,
    const GraphicsExecutionContextIdentity& context) const
{
  return std::any_of(m_outstandingWork.begin(), m_outstandingWork.end(),
                     [&](const auto& value)
                     { return value.IsExactFor(work, content, presentation, context); });
}

std::optional<TargetRenderUseRecord> LibplaceboRenderTargetResource::FindOutstandingRenderUse(
    const RendererWorkIdentity& work, const GraphicsExecutionContextIdentity& context) const
{
  if (context != m_descriptor.identity.executionContext)
    return std::nullopt;
  const auto item = std::find_if(m_outstandingWork.begin(), m_outstandingWork.end(),
                                 [&work](const auto& value) { return value.work == work; });
  if (item == m_outstandingWork.end() || item->completion.executionContext != context)
    return std::nullopt;
  return *item;
}

LibplaceboRenderTargetStatus LibplaceboRenderTargetResource::ReservePresentationUse(
    const RendererPresentationUseIdentity& use)
{
  if (!use.IsValid() || use.target != m_descriptor.identity)
    return LibplaceboRenderTargetStatus::STALE_TARGET;
  if (m_lifecycle != LibplaceboRenderTargetLifecycle::ACTIVE)
    return LibplaceboRenderTargetStatus::INVALID_STATE;
  if (!m_content || m_content->identity != use.content ||
      !SamePresentationIdentity(m_content->presentation, use.presentation) ||
      m_content->lifecycle != RenderTargetContentLifecycle::PRESENTABLE ||
      !HasOutstandingRenderUse(use.renderedWork, use.content, use.presentation, use.executionContext))
    return LibplaceboRenderTargetStatus::STALE_CONTENT;
  if (std::any_of(m_presenterUses.begin(), m_presenterUses.end(),
                  [&](const auto& item) { return item.identity == use; }))
    return LibplaceboRenderTargetStatus::INVALID_STATE;
  m_content->lifecycle = RenderTargetContentLifecycle::PRESENTATION_RESERVED;
  m_presenterUses.push_back({use, RendererPresentationUseLifecycle::PROVISIONAL,
                             RendererCompletionState::PENDING});
  return LibplaceboRenderTargetStatus::SUCCESS;
}

LibplaceboRenderTargetStatus LibplaceboRenderTargetResource::CancelPresentationUse(
    const RendererPresentationUseIdentity& use)
{
  const auto item = std::find_if(m_presenterUses.begin(), m_presenterUses.end(),
                                 [&](const auto& value) { return value.identity == use; });
  if (item == m_presenterUses.end())
    return LibplaceboRenderTargetStatus::STALE_CONTENT;
  if (item->lifecycle != RendererPresentationUseLifecycle::PROVISIONAL)
    return LibplaceboRenderTargetStatus::INVALID_STATE;
  if (!m_content || m_content->identity != use.content ||
      m_content->lifecycle != RenderTargetContentLifecycle::PRESENTATION_RESERVED)
    return LibplaceboRenderTargetStatus::STALE_CONTENT;
  m_content->lifecycle = RenderTargetContentLifecycle::PRESENTABLE;
  m_presenterUses.erase(item);
  return LibplaceboRenderTargetStatus::SUCCESS;
}

LibplaceboRenderTargetStatus LibplaceboRenderTargetResource::SubmitPresentationUse(
    const RendererPresentationUseIdentity& use, bool submitted)
{
  const auto item = std::find_if(m_presenterUses.begin(), m_presenterUses.end(),
                                 [&](const auto& value) { return value.identity == use; });
  if (item == m_presenterUses.end())
    return LibplaceboRenderTargetStatus::STALE_CONTENT;
  if (item->lifecycle != RendererPresentationUseLifecycle::PROVISIONAL || !m_content ||
      m_content->identity != use.content ||
      m_content->lifecycle != RenderTargetContentLifecycle::PRESENTATION_RESERVED)
    return LibplaceboRenderTargetStatus::INVALID_STATE;
  item->lifecycle = submitted ? RendererPresentationUseLifecycle::PENDING
                              : RendererPresentationUseLifecycle::FAILED_CONTAINMENT;

  if (submitted)
  {
    // Presentation borrows retained rendered content; it does not consume it.
    // Kodi may ask for the same CURRENT frame on every display refresh, most
    // visibly while paused or when a 24 fps frame is repeated on a faster
    // output. Keep the exact content presentable until a newer render replaces
    // it or target retirement explicitly discards it.
    m_content->lifecycle = RenderTargetContentLifecycle::PRESENTABLE;
  }
  else
  {
    // A failed post-issue presentation is containment: do not authorize a
    // later repeat from a transaction whose native presentation did not
    // successfully submit. Exact historical use/completion evidence remains
    // in m_presenterUses.
    m_content.reset();
  }
  return LibplaceboRenderTargetStatus::SUCCESS;
}

LibplaceboRenderTargetStatus LibplaceboRenderTargetResource::ReconcilePresentationUse(
    const RendererPresentationCompletionToken& completion)
{
  if (!completion.IsValid() || completion.executionContext != m_descriptor.identity.executionContext)
    return LibplaceboRenderTargetStatus::STALE_CONTEXT;
  const auto item = std::find_if(m_presenterUses.begin(), m_presenterUses.end(),
                                 [&](const auto& value) { return value.identity == completion.use; });
  if (item == m_presenterUses.end())
    return LibplaceboRenderTargetStatus::STALE_CONTENT;
  if (item->physicalCompletion == RendererCompletionState::COMPLETE)
    return LibplaceboRenderTargetStatus::INVALID_STATE;
  if (completion.state != RendererCompletionState::COMPLETE)
    return completion.state == RendererCompletionState::PENDING
               ? LibplaceboRenderTargetStatus::PENDING_BORROW
               : LibplaceboRenderTargetStatus::BACKEND_OR_DEVICE_LOST;
  item->physicalCompletion = RendererCompletionState::COMPLETE;
  item->lifecycle = RendererPresentationUseLifecycle::COMPLETE;
  // Exact terminal reconciliation is the sole permitted pruning boundary.
  m_presenterUses.erase(item);
  PruneCompletedRenderUses();
  return LibplaceboRenderTargetStatus::SUCCESS;
}

void LibplaceboRenderTargetResource::PruneCompletedRenderUses()
{
  std::erase_if(m_outstandingWork,
                [this](const auto& work)
                {
                  if (work.completion.state != RendererCompletionState::COMPLETE)
                    return false;
                  if (m_content && m_content->identity == work.content)
                    return false;
                  return !std::any_of(m_presenterUses.begin(), m_presenterUses.end(),
                                      [&work](const auto& use)
                                      {
                                        return use.identity.content == work.content &&
                                               use.identity.renderedWork == work.work;
                                      });
                });
}
} // namespace KODI::VIDEO::LIBPLACEBO
