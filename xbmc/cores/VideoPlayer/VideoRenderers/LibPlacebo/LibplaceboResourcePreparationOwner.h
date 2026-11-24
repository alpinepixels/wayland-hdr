/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboResourcePreparationTransaction.h"

#include <memory>

class VideoPicture;

namespace KODI::VIDEO::LIBPLACEBO
{

enum class LibplaceboResourcePreparationOwnerStatus
{
  READY,
  ABSENT,
  BUSY,
  RETIRED,
  STALE_IDENTITY,
};

//! Bounded, graph-owned preparation slot for one exact decoded source resource.
//!
//! The owning GL renderer or Vulkan runtime graph must serialize every call on its existing
//! graphics-operation owner. This class introduces no GPU device, thread, or presentation path.
class CLibplaceboResourcePreparationOwner final
{
public:
  explicit CLibplaceboResourcePreparationOwner(uint64_t graphGeneration)
    : m_graphGeneration(graphGeneration)
  {
  }
  ~CLibplaceboResourcePreparationOwner();

  CLibplaceboResourcePreparationOwner(const CLibplaceboResourcePreparationOwner&) = delete;
  CLibplaceboResourcePreparationOwner& operator=(const CLibplaceboResourcePreparationOwner&) =
      delete;

  [[nodiscard]] LibplaceboResourcePreparationEvidence Prepare(
      ILibplaceboBackend& backend,
      ILibplaceboFrameImporter& importer,
      std::shared_ptr<const VideoPicture> picture,
      const LibplaceboResourcePreparationIdentity& identity);

  [[nodiscard]] LibplaceboOperationStatus Commit(
      const LibplaceboResourcePreparationIdentity& identity) noexcept;

  [[nodiscard]] LibplaceboPreparedResourceHandoffResult TransferToPresentation(
      const LibplaceboResourcePreparationIdentity& identity,
      const VideoPictureIdentity& picture,
      const PresentationResourceLease& presentation);
  [[nodiscard]] LibplaceboOperationStatus RestoreRejectedHandoff(
      const LibplaceboResourcePreparationIdentity& identity,
      const VideoPictureIdentity& picture,
      const PresentationResourceLease& presentation,
      LibplaceboImportedResourceBundle& imported);
  [[nodiscard]] LibplaceboOperationStatus ConfirmPresentationHandoff(
      const LibplaceboResourcePreparationIdentity& identity) noexcept;

  [[nodiscard]] bool IsCommittedFor(const VideoPictureIdentity& picture) const noexcept;
  [[nodiscard]] bool HasPreparationFor(const VideoPictureIdentity& picture) const noexcept;
  [[nodiscard]] LibplaceboFrameImporterKind PreparedImporterKind() const noexcept
  {
    return m_transaction ? m_transaction->ImporterKind() : LibplaceboFrameImporterKind::UNKNOWN;
  }

  //! Retire an unpublished import before its graph/backend is destroyed.
  [[nodiscard]] LibplaceboOperationStatus Retire();

  //! Close preparation admission after the graph owner begins retirement.
  void Close() noexcept { m_accepting = false; }

  [[nodiscard]] bool HasOutstandingResource() const noexcept
  {
    return m_pendingHandoff.has_value() ||
           (m_transaction != nullptr && !m_transaction->CanBeDestroyed());
  }
  [[nodiscard]] bool IsAccepting() const noexcept { return m_accepting; }
  [[nodiscard]] const std::optional<LibplaceboResourcePreparationIdentity>& Identity() const
      noexcept;

private:
  void ResetTerminalTransaction() noexcept;

  std::unique_ptr<CLibplaceboResourcePreparationTransaction> m_transaction;
  std::optional<LibplaceboResourcePreparationEvidence> m_evidence;
  std::optional<LibplaceboResourcePreparationIdentity> m_pendingHandoff;
  bool m_accepting{true};
  const uint64_t m_graphGeneration{};
};

} // namespace KODI::VIDEO::LIBPLACEBO
