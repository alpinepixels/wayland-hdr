/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "GraphicsExecutionContext.h"
#include "LibplaceboCompletion.h"
#include "LibplaceboImportedResource.h"
#include "LibplaceboRenderTarget.h"
#include "PresentationResources.h"
#include "QualifiedLayeredPresentationResources.h"
#include "RendererCompletion.h"
#include "RendererSlotHandle.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/VideoColorRenderRequest.h"
#include "cores/VideoPlayer/VideoRenderers/RendererQualifiedExecution.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace KODI::VIDEO::LIBPLACEBO
{

class ILibplaceboFrameImporter;
struct LibplaceboBackendSnapshot;
class CLibplaceboRendererSlots;

enum class RendererSlotLifecycleState
{
  FREE,
  OCCUPIED,
  RETIRING,
};

/*!\brief Renderer-local state of one contributing resource lease. */
enum class RendererResourceLifecycleState
{
  NOT_IMPORTED,
  IMPORTED,
  RETIRING,
  TERMINAL,
};

struct RendererSlotResourceState
{
  PresentationResourceLease lease;
  RendererResourceLifecycleState state{RendererResourceLifecycleState::NOT_IMPORTED};

  // Empty means no ordinary render/backend work was submitted. Imported
  // staging work is tracked separately below; renderer-wide idle is never
  // completion evidence.
  std::vector<RendererCompletionToken> outstandingWork;
  struct RenderWorkRecord
  {
    RendererCompletionToken completion;
    VideoPictureIdentity presentation;
    LibplaceboRenderTargetIdentity target;
    RenderTargetContentIdentity content;
    std::vector<PresentationResourceLease> participants;
  };
  std::vector<RenderWorkRecord> renderWork;
  std::unique_ptr<LibplaceboImportedResourceBundle> imported;
  // A description borrow protects only the imported resource lifetime. It is
  // deliberately not renderer-work authorization.
  uint32_t activeBorrows{};
  bool retirementRequested{};
  // The importer is retiring this exact bundle outside the slot metadata lock.
  // Readers must not inspect its mutable backend fields while this is set.
  bool externalRetirementInProgress{};
  // The top-level importer that owns the attached bundle's retirement path.
  // This can differ from imported->importer when a source importer (for
  // example VAAPI) delegates image realization to EXTERNAL_IMAGE.
  std::optional<LibplaceboFrameImporterKind> retirementImporterKind;
};

struct RendererSlotResourceSnapshot
{
  PresentationResourceLease lease;
  RendererResourceLifecycleState state{RendererResourceLifecycleState::NOT_IMPORTED};
  std::vector<RendererCompletionToken> outstandingWork;
  std::vector<RendererSlotResourceState::RenderWorkRecord> renderWork;
  std::vector<LibplaceboImportedImageDescriptor> importedImages;
  // Realizer that created the imported image bundle.
  std::optional<LibplaceboFrameImporterKind> importerKind;
  uint32_t activeBorrows{};
  bool retirementRequested{};
  // Source importer that owns bundle retirement; distinct from importerKind.
  std::optional<LibplaceboFrameImporterKind> retirementImporterKind;
};

/*!\brief One slot-owned submission held until the exact GL execution point.
 *
 * CopyRef retains the decoder/video-buffer reference.  This is intentionally
 * part of the existing generation-qualified slot occupancy, not a second
 * renderer queue and not a pointer-identity handoff.
 */
struct RendererSlotStagedSubmission
{
  std::unique_ptr<const VideoPicture> picture;
  KODI::VIDEO::QualifiedVideoExecution execution;
  PresentationResourceLease primary;
  // The value carries opaque source-lifetime owners only. It never stores an
  // AVFrame pointer in renderer state; a successful auxiliary importer moves
  // the exact enhancement owner beneath its imported bundle before staging is
  // released.
  std::optional<QualifiedLayeredPresentationResources> layeredResources;
};

struct RendererSlotSnapshot
{
  RendererSlotHandle handle;
  RendererSlotLifecycleState state{RendererSlotLifecycleState::FREE};
  VideoPictureIdentity presentationIdentity;
  PresentationResourceSet resources;
  GraphicsExecutionContextIdentity executionContext;
  // Immutable source timestamps retained with the exact renderer-slot
  // lifetime. They are diagnostics/execution binding data, never slot or
  // presentation authority.
  double pts{};
  double dts{};
  std::vector<RendererSlotResourceSnapshot> resourceStates;
};

enum class RendererSlotAcquireStatus
{
  ACCEPTED,
  INVALID_PRESENTATION,
  INVALID_RESOURCE_SET,
  INVALID_CONTEXT,
  UNSUPPORTED_RESOURCE_SET,
  NO_FREE_SLOT,
  GENERATION_EXHAUSTED,
};

struct RendererSlotAcquireResult
{
  RendererSlotAcquireStatus status{RendererSlotAcquireStatus::INVALID_RESOURCE_SET};
  RendererSlotHandle handle;

  [[nodiscard]] bool IsAccepted() const { return status == RendererSlotAcquireStatus::ACCEPTED; }
};

enum class RendererSlotTransitionStatus
{
  ACCEPTED,
  ALREADY_RETIRING,
  ALREADY_TERMINAL,
  STALE_SLOT,
  STALE_CONTEXT,
  INVALID_RESOURCE,
  INVALID_STATE,
  PENDING_COMPLETION,
  PENDING_RESOURCE_BORROW,
  PENDING_IMPORTED_RESOURCE,
  BACKEND_ERROR,
};

enum class RendererSlotBorrowStatus
{
  ACCEPTED,
  STALE_SLOT,
  STALE_PRESENTATION,
  STALE_RESOURCE,
  STALE_CONTEXT,
  RETIRING,
  INVALID_STATE,
  INVALID_IMPORTED_RESOURCE,
};

/*!
 * Move-only, generation-qualified lifetime borrow of an attached imported
 * bundle. It never owns a pl_tex and it does not authorize renderer work.
 */
class LibplaceboImportedResourceBorrow
{
public:
  LibplaceboImportedResourceBorrow() = default;
  LibplaceboImportedResourceBorrow(const LibplaceboImportedResourceBorrow&) = delete;
  LibplaceboImportedResourceBorrow& operator=(const LibplaceboImportedResourceBorrow&) = delete;
  LibplaceboImportedResourceBorrow(LibplaceboImportedResourceBorrow&& other) noexcept;
  LibplaceboImportedResourceBorrow& operator=(LibplaceboImportedResourceBorrow&& other) noexcept;
  ~LibplaceboImportedResourceBorrow();

  [[nodiscard]] bool IsValid() const { return m_bundle != nullptr; }
  [[nodiscard]] const LibplaceboImportedResourceBundle& Bundle() const { return *m_bundle; }
  [[nodiscard]] const RendererSlotHandle& Slot() const { return m_slot; }
  [[nodiscard]] const VideoPictureIdentity& PresentationIdentity() const { return m_presentation; }
  [[nodiscard]] const PresentationResourceLease& Resource() const { return m_resource; }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const
  {
    return m_context;
  }
  void Reset();

private:
  friend class CLibplaceboRendererSlots;
  LibplaceboImportedResourceBorrow(CLibplaceboRendererSlots& slots,
                                   RendererSlotHandle slot,
                                   VideoPictureIdentity presentation,
                                   PresentationResourceLease resource,
                                   GraphicsExecutionContextIdentity context,
                                   const LibplaceboImportedResourceBundle& bundle)
    : m_slots(&slots),
      m_slot(slot),
      m_presentation(presentation),
      m_resource(std::move(resource)),
      m_context(context),
      m_bundle(&bundle)
  {
  }

  CLibplaceboRendererSlots* m_slots{};
  RendererSlotHandle m_slot;
  VideoPictureIdentity m_presentation;
  PresentationResourceLease m_resource;
  GraphicsExecutionContextIdentity m_context;
  const LibplaceboImportedResourceBundle* m_bundle{};
};

struct RendererSlotBorrowResult
{
  RendererSlotBorrowStatus status{RendererSlotBorrowStatus::INVALID_STATE};
  std::optional<LibplaceboImportedResourceBorrow> borrow;

  [[nodiscard]] bool IsAccepted() const { return status == RendererSlotBorrowStatus::ACCEPTED; }
};

enum class RendererSlotImportStatus
{
  ACCEPTED,
  STALE_SLOT,
  STALE_CONTEXT,
  STALE_RESOURCE,
  INVALID_STATE,
  INVALID_IMPORTED_RESOURCE,
  BACKEND_ERROR,
};

enum class RendererSlotStageStatus
{
  ACCEPTED,
  STALE_SLOT,
  STALE_CONTEXT,
  STALE_RESOURCE,
  INVALID_STATE,
};

enum class RendererWorkTransitionStatus
{
  ACCEPTED,
  ALREADY_REGISTERED,
  STALE_SLOT,
  STALE_CONTEXT,
  STALE_RESOURCE,
  STALE_WORK,
  INVALID_STATE,
  INVALID_COMPLETION,
  PENDING_COMPLETION,
  BACKEND_ERROR,
};

enum class RendererSlotShutdownStatus
{
  QUIESCENT,
  PENDING_COMPLETION,
};

/*!\brief Renderer-owned resource table, separate from RenderManager scheduling.
 *
 * This helper records renderer-local resource ownership only. It neither
 * imports, renders, schedules, nor accepts public CBaseRenderer submission.
 * The single-primary public path uses ReserveCurrentExecution(); the broader
 * structural reservation is intentionally limited to deterministic ownership
 * tests until a future slice authorizes auxiliary execution.
 */
class CLibplaceboRendererSlots
{
public:
  explicit CLibplaceboRendererSlots(std::size_t slotCount);

  CLibplaceboRendererSlots(const CLibplaceboRendererSlots&) = delete;
  CLibplaceboRendererSlots& operator=(const CLibplaceboRendererSlots&) = delete;

  [[nodiscard]] RendererSlotAcquireResult ReserveCurrentExecution(
      const PresentationResourceSet& resources, const GraphicsExecutionContextIdentity& context);

  /*! \brief Reserve one already-qualified PRIMARY + enhancement resource set.
   *
   * This remains the same generation-qualified renderer slot authority as the
   * primary path. It is intentionally narrow: one exact ENHANCEMENT_LAYER is
   * accepted only after the caller has passed the layered qualification
   * boundary.
   */
  [[nodiscard]] RendererSlotAcquireResult ReserveCurrentLayeredExecution(
      const PresentationResourceSet& resources, const GraphicsExecutionContextIdentity& context);

  // Structural ownership only: no importer, execution, or presentation path
  // calls this for auxiliary resources in S02.1.
  [[nodiscard]] RendererSlotAcquireResult ReserveForStructuralOwnership(
      const PresentationResourceSet& resources, const GraphicsExecutionContextIdentity& context);

  [[nodiscard]] RendererSlotTransitionStatus Retire(
      const RendererSlotHandle& handle, const GraphicsExecutionContextIdentity& context);
  [[nodiscard]] RendererSlotTransitionStatus TerminalizeResource(
      const RendererSlotHandle& handle,
      const PresentationResourceLease& resource,
      const GraphicsExecutionContextIdentity& context);
  [[nodiscard]] RendererSlotImportStatus AttachImportedResource(
      const RendererSlotHandle& handle,
      const PresentationResourceLease& resource,
      const GraphicsExecutionContextIdentity& context,
      LibplaceboImportedResourceBundle& imported,
      ILibplaceboFrameImporter& importer,
      const LibplaceboBackendSnapshot& backend);
  //! Attach without retiring on rejection. The caller retains the candidate and its retirement
  //! authority, which is required while a provisional preparation is being handed off.
  [[nodiscard]] RendererSlotImportStatus TryAttachImportedResource(
      const RendererSlotHandle& handle,
      const PresentationResourceLease& resource,
      const GraphicsExecutionContextIdentity& context,
      LibplaceboImportedResourceBundle& imported,
      ILibplaceboFrameImporter& importer,
      const LibplaceboBackendSnapshot& backend);
  [[nodiscard]] RendererSlotStageStatus StageSubmission(
      const RendererSlotHandle& handle,
      const PresentationResourceLease& resource,
      const GraphicsExecutionContextIdentity& context,
      const VideoPicture& picture,
      const KODI::VIDEO::QualifiedVideoExecution& execution);
  [[nodiscard]] RendererSlotStageStatus StageSubmission(
      const RendererSlotHandle& handle,
      const PresentationResourceLease& resource,
      const GraphicsExecutionContextIdentity& context,
      const VideoPicture& picture,
      const KODI::VIDEO::VideoColorRenderRequest& color)
  {
    return StageSubmission(handle, resource, context, picture,
                           KODI::VIDEO::QualifiedVideoExecution::Process(color));
  }
  [[nodiscard]] RendererSlotStageStatus StageLayeredSubmission(
      const RendererSlotHandle& handle,
      const GraphicsExecutionContextIdentity& context,
      const VideoPicture& picture,
      const KODI::VIDEO::QualifiedVideoExecution& execution,
      QualifiedLayeredPresentationResources layeredResources);
  [[nodiscard]] std::shared_ptr<const RendererSlotStagedSubmission> FindStagedSubmission(
      const RenderFrameHandle& presentationHandle,
      const GraphicsExecutionContextIdentity& context,
      RendererSlotHandle* slot = nullptr) const;

  /*!
   * \brief Exact qualified execution retained after decoder staging is released.
   *
   * This authority belongs to the renderer-slot presentation lifetime. It
   * deliberately does not retain VideoPicture or decoder-buffer ownership.
   * Imported-resource lifetime remains owned independently by resourceStates.
   */
  [[nodiscard]] std::optional<KODI::VIDEO::QualifiedVideoExecution> FindRetainedExecution(
      const RenderFrameHandle& presentationHandle,
      const GraphicsExecutionContextIdentity& context,
      RendererSlotHandle* slot = nullptr) const;

  [[nodiscard]] std::optional<RendererSlotHandle> FindSlotForPresentation(
      const RenderFrameHandle& presentationHandle,
      const GraphicsExecutionContextIdentity& context) const;
  [[nodiscard]] std::vector<RendererSlotHandle> FindSlotsForPresentation(
      const RenderFrameHandle& presentationHandle,
      const GraphicsExecutionContextIdentity& context) const;
  void ClearStagedSubmission(const RendererSlotHandle& handle,
                             const GraphicsExecutionContextIdentity& context);
  [[nodiscard]] RendererSlotTransitionStatus RetireImportedResource(
      const RendererSlotHandle& handle,
      const PresentationResourceLease& resource,
      const LibplaceboBackendSnapshot& backend,
      ILibplaceboFrameImporter& importer);
  [[nodiscard]] RendererSlotBorrowResult AcquireImportedResourceBorrow(
      const RendererSlotHandle& handle,
      const VideoPictureIdentity& presentation,
      const PresentationResourceLease& resource,
      const GraphicsExecutionContextIdentity& context);

  // Structural ownership only: production S02.1A creates no backend work.
  // Later importer/render/presenter paths must use this exact identity rather
  // than manufacturing completion from a resource or renderer-wide idle state.
  [[nodiscard]] RendererWorkTransitionStatus RegisterWorkForStructuralOwnership(
      const RendererWorkIdentity& work, const GraphicsExecutionContextIdentity& context);
  [[nodiscard]] RendererWorkTransitionStatus ReconcileWorkCompletion(
      const RendererCompletionToken& completion);
  [[nodiscard]] RendererWorkTransitionStatus RegisterRenderWork(
      const RendererWorkIdentity& work,
      const RendererWorkContributors& contributors,
      const VideoPictureIdentity& presentation,
      const LibplaceboRenderTargetIdentity& target,
      const RenderTargetContentIdentity& content,
      const GraphicsExecutionContextIdentity& context);
  [[nodiscard]] RendererWorkTransitionStatus RegisterRenderWork(
      const RendererWorkIdentity& work,
      const VideoPictureIdentity& presentation,
      const LibplaceboRenderTargetIdentity& target,
      const RenderTargetContentIdentity& content,
      const GraphicsExecutionContextIdentity& context)
  {
    return RegisterRenderWork(work, RendererWorkContributors::SinglePrimary(work.resource),
                              presentation, target, content, context);
  }
  [[nodiscard]] RendererWorkTransitionStatus CancelRenderWork(
      const RendererWorkIdentity& work,
      const VideoPictureIdentity& presentation,
      const LibplaceboRenderTargetIdentity& target,
      const RenderTargetContentIdentity& content,
      const GraphicsExecutionContextIdentity& context);
  [[nodiscard]] RendererWorkTransitionStatus ReconcileRenderWork(
      const RendererCompletionToken& completion,
      const VideoPictureIdentity& presentation,
      const LibplaceboRenderTargetIdentity& target,
      const RenderTargetContentIdentity& content);

  [[nodiscard]] std::optional<RendererSlotSnapshot> Snapshot(
      const RendererSlotHandle& handle) const;
  // Value-only diagnostic enumeration. No slot/resource state is changed.
  [[nodiscard]] std::vector<RendererSlotSnapshot> Snapshots() const;
  [[nodiscard]] RendererSlotShutdownStatus Shutdown();

private:
  struct RendererSlotRecord
  {
    struct RendererSlotOccupancy
    {
      RendererSlotHandle handle;
      RendererSlotLifecycleState state{RendererSlotLifecycleState::FREE};
      VideoPictureIdentity presentationIdentity;
      PresentationResourceSet resources;
      GraphicsExecutionContextIdentity executionContext;
      double pts{};
      double dts{};
      std::vector<RendererSlotResourceState> resourceStates;

      // Short-lived decoder submission. ClearStagedSubmission() releases the
      // VideoPicture CopyRef after the importer assumes physical source
      // lifetime.
      // Readers retain an immutable payload after releasing m_mutex. Replacing
      // or clearing the slot therefore cannot destroy a payload in use.
      std::shared_ptr<const RendererSlotStagedSubmission> stagedSubmission;

      // Qualified renderer-work authority belongs to the exact slot lifetime,
      // not to the temporary decoder-picture staging object. Field-aware
      // realization may therefore execute another pass from the same imported
      // resource without retaining or re-importing VideoPicture.
      std::optional<KODI::VIDEO::QualifiedVideoExecution> retainedExecution;
    };

    uint64_t lastGeneration{};
    RendererSlotLifecycleState state{RendererSlotLifecycleState::FREE};
    std::optional<RendererSlotOccupancy> occupancy;
  };

  [[nodiscard]] RendererSlotAcquireResult Reserve(const PresentationResourceSet& resources,
                                                  const GraphicsExecutionContextIdentity& context);
  [[nodiscard]] RendererSlotRecord* FindExactSlot(const RendererSlotHandle& handle);
  [[nodiscard]] const RendererSlotRecord* FindExactSlot(const RendererSlotHandle& handle) const;
  [[nodiscard]] static RendererSlotSnapshot MakeSnapshot(
      const RendererSlotRecord::RendererSlotOccupancy& slot);
  [[nodiscard]] static bool AllResourcesTerminal(
      const RendererSlotRecord::RendererSlotOccupancy& slot);
  [[nodiscard]] static bool AllOutstandingWorkTerminal(const RendererSlotResourceState& resource);
  void ReleaseImportedResourceBorrow(const RendererSlotHandle& handle,
                                     const VideoPictureIdentity& presentation,
                                     const PresentationResourceLease& resource,
                                     const GraphicsExecutionContextIdentity& context,
                                     const LibplaceboImportedResourceBundle* bundle);
  [[nodiscard]] std::optional<RendererSlotRecord::RendererSlotOccupancy> ReturnSlotToFree(
      RendererSlotRecord& slot);

  friend class LibplaceboImportedResourceBorrow;

  // Protects all mutable slot records and occupancy metadata. Never held while
  // calling an importer/backend or waiting for GPU completion.
  mutable std::mutex m_mutex;
  std::vector<RendererSlotRecord> m_slots;
};

} // namespace KODI::VIDEO::LIBPLACEBO
