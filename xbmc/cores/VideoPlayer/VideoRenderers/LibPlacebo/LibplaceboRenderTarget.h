/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboBackend.h"
#include "RendererCompletion.h"
#include "cores/VideoPlayer/VideoRenderers/VideoPresentationWorkTicket.h"
#include "rendering/GraphicsRenderTargetIdentity.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace KODI::RENDERING::VULKAN
{
class CVulkanLibplaceboRenderTargetProvider;
class VulkanLibplaceboProducerBundle;
}
namespace KODI::RENDERING::VULKAN::TEST
{
class VulkanCompletedVideoTargetPublicationTestAccess;
}
namespace KODI::VIDEO
{
enum class OutputEncoding;
}

namespace KODI::VIDEO::LIBPLACEBO
{
class LibplaceboRenderTargetPhysicalResource
{
public:
  virtual ~LibplaceboRenderTargetPhysicalResource() = default;
  virtual void Destroy(pl_tex& texture) noexcept = 0;
};

/*!\brief Exact target storage representation, independent of output color encoding. */
enum class LibplaceboRenderTargetFormat
{
  NONE,
  FLOAT_RGBA_16,
  UNORM_RGBA_16,
  UNORM_A2B10G10R10,
  UNORM_RGBA_8,
  UNORM_BGRA_8,
};

[[nodiscard]] bool IsLibplaceboRenderTargetTextureCompatible(
    LibplaceboRenderTargetFormat format, pl_tex texture) noexcept;
[[nodiscard]] bool IsLibplaceboRenderTargetFormatSupportedForOutput(
    LibplaceboRenderTargetFormat format, KODI::VIDEO::OutputEncoding encoding) noexcept;

[[nodiscard]] inline constexpr bool IsValidLibplaceboRenderTargetFormat(
    LibplaceboRenderTargetFormat format) noexcept
{
  switch (format)
  {
    case LibplaceboRenderTargetFormat::FLOAT_RGBA_16:
    case LibplaceboRenderTargetFormat::UNORM_RGBA_16:
    case LibplaceboRenderTargetFormat::UNORM_A2B10G10R10:
    case LibplaceboRenderTargetFormat::UNORM_RGBA_8:
    case LibplaceboRenderTargetFormat::UNORM_BGRA_8:
      return true;
    case LibplaceboRenderTargetFormat::NONE:
      return false;
  }
  return false;
}

/*!\brief Exact replacement lifetime of one backend-neutral render target. */
using LibplaceboRenderTargetIdentity = KODI::RENDERING::GraphicsRenderTargetIdentity;

struct LibplaceboRenderTargetDescriptor
{
  LibplaceboRenderTargetIdentity identity;
  uint32_t width{};
  uint32_t height{};
  LibplaceboRenderTargetFormat format;

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return identity.IsValid() && width != 0 && height != 0 &&
           IsValidLibplaceboRenderTargetFormat(format);
  }
};

/*!
 * Exact pixel-content lifetime within one target allocation. Target identity
 * alone names storage only; this value names the one render work that wrote
 * the current contents of that storage.
 */
struct RenderTargetContentIdentity
{
  LibplaceboRenderTargetIdentity target;
  RendererWorkIdentity renderedWork;
  uint64_t contentGeneration{};

  [[nodiscard]] bool IsValid() const
  {
    return target.IsValid() && renderedWork.IsValid() && contentGeneration != 0;
  }
  [[nodiscard]] bool operator==(const RenderTargetContentIdentity& other) const
  {
    return target == other.target && renderedWork == other.renderedWork &&
           contentGeneration == other.contentGeneration;
  }
  [[nodiscard]] bool operator!=(const RenderTargetContentIdentity& other) const
  {
    return !(*this == other);
  }
};

enum class RenderTargetContentLifecycle
{
  NONE,
  PROVISIONAL,
  COMMITTED,
  PRESENTABLE,
  PRESENTATION_RESERVED,
  FAILED_CONTAINMENT,
  RETIRED,
};

struct RenderTargetContentRecord
{
  RenderTargetContentIdentity identity;
  VideoPictureIdentity presentation;
  RendererCompletionState physicalCompletion{RendererCompletionState::INVALID};
  RenderTargetContentLifecycle lifecycle{RenderTargetContentLifecycle::NONE};

  [[nodiscard]] bool IsCurrent() const
  {
    return identity.IsValid() && lifecycle != RenderTargetContentLifecycle::NONE &&
           lifecycle != RenderTargetContentLifecycle::RETIRED;
  }
  [[nodiscard]] bool IsPresentable() const
  {
    return lifecycle == RenderTargetContentLifecycle::PRESENTABLE;
  }
};

/*!
 * Exact presentation operation borrowing one retained current target-content
 * lifetime. A successful presentation does not consume the content; the same
 * rendered image may be presented repeatedly until replacement or retirement.
 * The generation is independent of all nested lifetimes and is allocated only
 * by the standalone presenter coordinator.
 */
struct RendererPresentationUseIdentity
{
  VideoPictureIdentity presentation;
  RendererWorkIdentity renderedWork;
  RenderTargetContentIdentity content;
  LibplaceboRenderTargetIdentity target;
  GraphicsExecutionContextIdentity executionContext;
  uint64_t presentationUseGeneration{};

  [[nodiscard]] bool IsValid() const
  {
    return presentation.IsPresentationAdmissible() && renderedWork.IsValid() && content.IsValid() &&
           target.IsValid() && executionContext.IsValid() && presentationUseGeneration != 0 &&
           content.target == target && content.renderedWork == renderedWork &&
           target.executionContext == executionContext;
  }
  [[nodiscard]] bool operator==(const RendererPresentationUseIdentity& other) const
  {
    return presentation.epoch == other.presentation.epoch &&
           presentation.sequence == other.presentation.sequence &&
           presentation.timelineGeneration == other.presentation.timelineGeneration &&
           renderedWork == other.renderedWork && content == other.content && target == other.target &&
           executionContext == other.executionContext &&
           presentationUseGeneration == other.presentationUseGeneration;
  }
  [[nodiscard]] bool operator!=(const RendererPresentationUseIdentity& other) const
  {
    return !(*this == other);
  }
};

// A preparation read protects exact completed target content for a
// non-presenting consumer (for example early VIDEO_GUI preparation). It is
// deliberately distinct from RendererPresentationUseIdentity: it conveys no
// presentation/currentness authority and never changes content lifecycle.
struct RendererPreparationReadIdentity
{
  KODI::VIDEO::VideoPresentationWorkTicketIdentity workTicketIdentity;
  VideoPictureIdentity source;
  RendererWorkIdentity renderedWork;
  RenderTargetContentIdentity content;
  LibplaceboRenderTargetIdentity target;
  GraphicsExecutionContextIdentity executionContext;
  uint64_t useGeneration{};

  [[nodiscard]] bool IsValid() const
  {
    return workTicketIdentity.IsValid() && source.IsPresentationAdmissible() &&
           renderedWork.IsValid() && content.IsValid() &&
           target.IsValid() && executionContext.IsValid() && useGeneration != 0 &&
           content.target == target && content.renderedWork == renderedWork &&
           target.executionContext == executionContext;
  }
  bool operator==(const RendererPreparationReadIdentity&) const = default;
};

enum class RendererPreparationReadLifecycle
{
  PROVISIONAL,
  PENDING,
  FAILED_CONTAINMENT,
};

struct TargetPreparationReadRecord
{
  RendererPreparationReadIdentity identity;
  RendererPreparationReadLifecycle lifecycle{RendererPreparationReadLifecycle::PROVISIONAL};
};

class LibplaceboRenderTargetResource;

// Move-only pre-submit lease. Destruction/cancel releases only a provisional
// read; accepted or uncertain reads are retained by the target until exact
// completion reconciliation.
class LibplaceboTargetPreparationReadLease final
{
public:
  LibplaceboTargetPreparationReadLease() = default;
  ~LibplaceboTargetPreparationReadLease();
  LibplaceboTargetPreparationReadLease(const LibplaceboTargetPreparationReadLease&) = delete;
  LibplaceboTargetPreparationReadLease& operator=(
      const LibplaceboTargetPreparationReadLease&) = delete;
  LibplaceboTargetPreparationReadLease(LibplaceboTargetPreparationReadLease&&) noexcept;
  LibplaceboTargetPreparationReadLease& operator=(
      LibplaceboTargetPreparationReadLease&&) noexcept;

  [[nodiscard]] bool IsValid() const noexcept { return m_target != nullptr && m_active; }
  [[nodiscard]] const RendererPreparationReadIdentity& Identity() const noexcept
  {
    return m_identity;
  }
  [[nodiscard]] bool Cancel() noexcept;
  [[nodiscard]] bool MarkSubmitted() noexcept;

private:
  friend class LibplaceboRenderTargetResource;
  LibplaceboTargetPreparationReadLease(LibplaceboRenderTargetResource* target,
                                       RendererPreparationReadIdentity identity) noexcept
    : m_target(target), m_identity(std::move(identity)), m_active(true)
  {
  }
  LibplaceboRenderTargetResource* m_target{};
  RendererPreparationReadIdentity m_identity;
  bool m_active{};
};

enum class RendererPresentationUseLifecycle
{
  PROVISIONAL,
  PENDING,
  FAILED_CONTAINMENT,
  COMPLETE,
};

struct RendererPresentationCompletionToken
{
  GraphicsExecutionContextIdentity executionContext;
  RendererPresentationUseIdentity use;
  RendererCompletionState state{RendererCompletionState::INVALID};

  [[nodiscard]] bool IsValid() const
  {
    return executionContext.IsValid() && use.IsValid() && state != RendererCompletionState::INVALID &&
           executionContext == use.executionContext;
  }
};

struct TargetRenderUseRecord
{
  RendererWorkIdentity work;
  RenderTargetContentIdentity content;
  VideoPictureIdentity presentation;
  RendererCompletionToken completion;

  [[nodiscard]] bool IsExactFor(const RendererWorkIdentity& expectedWork,
                                const RenderTargetContentIdentity& expectedContent,
                                const VideoPictureIdentity& expectedPresentation,
                                const GraphicsExecutionContextIdentity& context) const;
};

struct TargetPresenterUseRecord
{
  RendererPresentationUseIdentity identity;
  RendererPresentationUseLifecycle lifecycle{RendererPresentationUseLifecycle::PROVISIONAL};
  RendererCompletionState physicalCompletion{RendererCompletionState::PENDING};
};

/*!\brief Explicit, presently test-only, target allocation input.
 *
 * The provider issues the target generation. Callers supply neither a target
 * identity nor a source/output-policy-derived size.
 */
struct LibplaceboRenderTargetRequest
{
  GraphicsExecutionContextIdentity executionContext;
  uint32_t width{};
  uint32_t height{};
  LibplaceboRenderTargetFormat format{LibplaceboRenderTargetFormat::NONE};

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return executionContext.IsValid() && width != 0 && height != 0 &&
           IsValidLibplaceboRenderTargetFormat(format);
  }
};

enum class LibplaceboRenderTargetAdmission
{
  ACCEPTED,
  INVALID_DESCRIPTOR,
  UNSUPPORTED_FORMAT,
  UNSUPPORTED_CONTEXT,
  STALE_CONTEXT,
  UNAVAILABLE,
};

enum class LibplaceboRenderTargetLifecycle
{
  EMPTY,
  ACTIVE,
  RETIRING,
  TERMINAL,
};

enum class LibplaceboRenderTargetStatus
{
  SUCCESS,
  PENDING_BORROW,
  STALE_TARGET,
  STALE_CONTEXT,
  INVALID_STATE,
  UNSUPPORTED,
  UNAVAILABLE,
  BACKEND_OR_DEVICE_LOST,
  CONTENT_BUSY,
  STALE_CONTENT,
  PENDING_CONTENT,
};

/*!
 * Neutral target facts borrowed by later rendering. This deliberately is not
 * a color-qualified pl_frame and therefore cannot authorize rendering.
 */
struct LibplaceboRenderTargetView
{
  LibplaceboRenderTargetDescriptor descriptor;
  pl_tex texture{};

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return descriptor.IsStructurallyValid() && texture != nullptr;
  }
};

class LibplaceboRenderTargetResource;

class LibplaceboRenderTargetBorrow
{
public:
  LibplaceboRenderTargetBorrow() = default;
  LibplaceboRenderTargetBorrow(const LibplaceboRenderTargetBorrow&) = delete;
  LibplaceboRenderTargetBorrow& operator=(const LibplaceboRenderTargetBorrow&) = delete;
  LibplaceboRenderTargetBorrow(LibplaceboRenderTargetBorrow&&) noexcept;
  LibplaceboRenderTargetBorrow& operator=(LibplaceboRenderTargetBorrow&&) noexcept;
  ~LibplaceboRenderTargetBorrow();

  [[nodiscard]] bool IsValid() const { return m_resource != nullptr; }
  [[nodiscard]] const LibplaceboRenderTargetView& View() const { return m_view; }
  [[nodiscard]] LibplaceboRenderTargetResource* Resource() const { return m_resource; }
  void Reset();

private:
  friend class LibplaceboRenderTargetResource;
  LibplaceboRenderTargetBorrow(LibplaceboRenderTargetResource& resource,
                               LibplaceboRenderTargetView view);
  LibplaceboRenderTargetResource* m_resource{};
  LibplaceboRenderTargetView m_view;
};

/*!
 * Move-only neutral owner of one libplacebo-created destination texture.
 * Destruction is explicit and exact-context qualified; its destructor never
 * calls pl_tex_destroy.
 */
class LibplaceboRenderTargetResource
{
public:
  LibplaceboRenderTargetResource(const LibplaceboRenderTargetResource&) = delete;
  LibplaceboRenderTargetResource& operator=(const LibplaceboRenderTargetResource&) = delete;
  LibplaceboRenderTargetResource(LibplaceboRenderTargetResource&&) = delete;
  LibplaceboRenderTargetResource& operator=(LibplaceboRenderTargetResource&&) = delete;
  ~LibplaceboRenderTargetResource();

  [[nodiscard]] const LibplaceboRenderTargetDescriptor& Descriptor() const { return m_descriptor; }
  [[nodiscard]] LibplaceboRenderTargetLifecycle Lifecycle() const { return m_lifecycle; }
  [[nodiscard]] uint32_t BorrowCount() const { return m_borrows; }
  [[nodiscard]] uint32_t OutstandingUseCount() const;
  [[nodiscard]] uint32_t PendingPresenterUseCount() const;
  [[nodiscard]] uint32_t PreparationReadUseCount() const
  {
    return static_cast<uint32_t>(m_preparationReads.size());
  }
  [[nodiscard]] bool HasPreparationRead(
      const RendererPreparationReadIdentity& identity) const noexcept;
  [[nodiscard]] uint32_t RenderUseRecordCount() const
  {
    return static_cast<uint32_t>(m_outstandingWork.size());
  }
  //! Emit a bounded, read-only snapshot of this target's physical owners/readers.
  void RecordFlightOwnershipSnapshot(uint64_t snapshotIdentity,
                                     uint64_t poolIdentity,
                                     uint64_t entryIndex,
                                     uint16_t poolState) const noexcept;
  [[nodiscard]] const std::optional<RenderTargetContentRecord>& CurrentContent() const
  {
    return m_content;
  }
  [[nodiscard]] bool IsCurrentPresentableContent(
      const VideoPictureIdentity& presentation,
      const RenderTargetContentIdentity& content,
      const GraphicsExecutionContextIdentity& context) const;
  [[nodiscard]] std::optional<LibplaceboRenderTargetBorrow> Borrow();
  [[nodiscard]] LibplaceboRenderTargetStatus RequestRetirement();
  [[nodiscard]] LibplaceboRenderTargetStatus Retire(const LibplaceboBackendSnapshot& backend,
                                                    void (*destroy)(pl_gpu, pl_tex*));
  [[nodiscard]] const LibplaceboRenderTargetPhysicalResource* PhysicalResource() const noexcept
  {
    return m_physical.get();
  }
  [[nodiscard]] LibplaceboRenderTargetPhysicalResource* PhysicalResource() noexcept
  {
    return m_physical.get();
  }

  [[nodiscard]] LibplaceboRenderTargetStatus RegisterWork(
      const RendererWorkIdentity& work, const GraphicsExecutionContextIdentity& context);
  [[nodiscard]] LibplaceboRenderTargetStatus RegisterWork(
      const RendererWorkIdentity& work,
      const RenderTargetContentIdentity& content,
      const VideoPictureIdentity& presentation,
      const GraphicsExecutionContextIdentity& context);
  [[nodiscard]] LibplaceboRenderTargetStatus CancelWork(
      const RendererWorkIdentity& work, const GraphicsExecutionContextIdentity& context);
  [[nodiscard]] LibplaceboRenderTargetStatus ReconcileWork(
      const RendererCompletionToken& completion);
  [[nodiscard]] LibplaceboRenderTargetStatus ReserveContent(
      const RenderTargetContentIdentity& content,
      const VideoPictureIdentity& presentation,
      const GraphicsExecutionContextIdentity& context);
  [[nodiscard]] LibplaceboRenderTargetStatus CommitContent(
      const RenderTargetContentIdentity& content, const GraphicsExecutionContextIdentity& context);
  [[nodiscard]] LibplaceboRenderTargetStatus CancelContent(
      const RenderTargetContentIdentity& content, const GraphicsExecutionContextIdentity& context);
  // The S10 pre-issue completion-capacity failure path may cancel a committed
  // content record only after its exact render work was cancelled and before
  // any GPU command could have issued.
  [[nodiscard]] LibplaceboRenderTargetStatus CancelCommittedContentPreIssue(
      const RenderTargetContentIdentity& content, const GraphicsExecutionContextIdentity& context);
  [[nodiscard]] LibplaceboRenderTargetStatus MarkContentSubmission(
      const RenderTargetContentIdentity& content,
      bool submitted,
      const GraphicsExecutionContextIdentity& context);
  [[nodiscard]] LibplaceboRenderTargetStatus RetireContent(
      const RenderTargetContentIdentity& content, const GraphicsExecutionContextIdentity& context);
  [[nodiscard]] bool HasOutstandingRenderUse(
      const RendererWorkIdentity& work,
      const RenderTargetContentIdentity& content,
      const VideoPictureIdentity& presentation,
      const GraphicsExecutionContextIdentity& context) const;
  [[nodiscard]] std::optional<TargetRenderUseRecord> FindOutstandingRenderUse(
      const RendererWorkIdentity& work, const GraphicsExecutionContextIdentity& context) const;
  [[nodiscard]] LibplaceboRenderTargetStatus ReservePresentationUse(
      const RendererPresentationUseIdentity& use);
  [[nodiscard]] LibplaceboRenderTargetStatus CancelPresentationUse(
      const RendererPresentationUseIdentity& use);
  [[nodiscard]] LibplaceboRenderTargetStatus SubmitPresentationUse(
      const RendererPresentationUseIdentity& use, bool submitted);
  [[nodiscard]] LibplaceboRenderTargetStatus ReconcilePresentationUse(
      const RendererPresentationCompletionToken& completion);
  [[nodiscard]] LibplaceboRenderTargetStatus ReservePreparationRead(
      const VideoPictureIdentity& source,
      KODI::VIDEO::VideoPresentationWorkTicketIdentity workTicketIdentity,
      const RendererWorkIdentity& work,
      const RenderTargetContentIdentity& content,
      const GraphicsExecutionContextIdentity& context,
      LibplaceboTargetPreparationReadLease& lease);
  [[nodiscard]] LibplaceboRenderTargetStatus CancelPreparationRead(
      const RendererPreparationReadIdentity& use) noexcept;
  [[nodiscard]] LibplaceboRenderTargetStatus SubmitPreparationRead(
      const RendererPreparationReadIdentity& use, bool submitted) noexcept;
  [[nodiscard]] LibplaceboRenderTargetStatus ReconcilePreparationRead(
      const RendererPreparationReadIdentity& use, RendererCompletionState completion) noexcept;

private:
  friend class KODI::RENDERING::VULKAN::TEST::VulkanCompletedVideoTargetPublicationTestAccess;
  friend class LibplaceboRenderTargetBorrow;
  friend class COpenGLLibplaceboRenderTargetProvider;
  friend class KODI::RENDERING::VULKAN::CVulkanLibplaceboRenderTargetProvider;
  // A joined producer may retain a render-work record for an externally owned output.
  // It does not own the physical texture and must never publish it as raw video.
  friend class KODI::RENDERING::VULKAN::VulkanLibplaceboProducerBundle;
  LibplaceboRenderTargetResource(
      LibplaceboRenderTargetDescriptor descriptor,
      pl_tex texture,
      std::unique_ptr<LibplaceboRenderTargetPhysicalResource> physical = {})
    : m_descriptor(std::move(descriptor)),
      m_texture(texture),
      m_physical(std::move(physical)),
      m_lifecycle(LibplaceboRenderTargetLifecycle::ACTIVE)
  {
  }
  void ReleaseBorrow();
  void PruneCompletedRenderUses();
  LibplaceboRenderTargetDescriptor m_descriptor;
  pl_tex m_texture{};
  std::unique_ptr<LibplaceboRenderTargetPhysicalResource> m_physical;
  LibplaceboRenderTargetLifecycle m_lifecycle{LibplaceboRenderTargetLifecycle::EMPTY};
  uint32_t m_borrows{};
  std::vector<TargetRenderUseRecord> m_outstandingWork;
  std::vector<TargetPresenterUseRecord> m_presenterUses;
  std::vector<TargetPreparationReadRecord> m_preparationReads;
  uint64_t m_nextPreparationReadGeneration{};
  std::optional<RenderTargetContentRecord> m_content;
  bool m_retirementRequested{};
  bool m_failNextPresenterUseRegistrationForTesting{};
};

/*!\brief Backend-neutral target-provider admission boundary.
 *
 * Allocation is implemented by backend providers in S05. Binding a target
 * into a color-qualified render request and presentation remain deferred, so
 * the interface exposes only neutral target facts.
 */
class ILibplaceboRenderTargetProvider
{
public:
  virtual ~ILibplaceboRenderTargetProvider() = default;

  [[nodiscard]] virtual LibplaceboRenderTargetAdmission CanProvide(
      const LibplaceboBackendSnapshot& backend,
      const LibplaceboRenderTargetRequest& request) const = 0;
};

struct LibplaceboRenderTargetResult
{
  LibplaceboRenderTargetStatus status{LibplaceboRenderTargetStatus::UNAVAILABLE};
  std::unique_ptr<LibplaceboRenderTargetResource> target;
};

/*!
 * Backend-neutral realization and retirement boundary for render targets.
 * Presentation-target identity and output semantics remain outside this seam.
 */
class IBackendRenderTargetRealizer : public ILibplaceboRenderTargetProvider
{
public:
  ~IBackendRenderTargetRealizer() override = default;

  [[nodiscard]] virtual LibplaceboRenderTargetResult Create(
      const LibplaceboBackendSnapshot& backend,
      const LibplaceboRenderTargetRequest& request) = 0;
  [[nodiscard]] virtual LibplaceboRenderTargetStatus Retire(
      LibplaceboRenderTargetResource& target,
      const LibplaceboBackendSnapshot& backend) const = 0;
};

} // namespace KODI::VIDEO::LIBPLACEBO
