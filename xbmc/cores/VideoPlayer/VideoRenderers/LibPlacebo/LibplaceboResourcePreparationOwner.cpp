/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "LibplaceboResourcePreparationOwner.h"

#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"

#include <cassert>
#include <utility>

namespace KODI::VIDEO::LIBPLACEBO
{

CLibplaceboResourcePreparationOwner::~CLibplaceboResourcePreparationOwner()
{
  assert(!HasOutstandingResource() &&
         "renderer graph must retire its provisional import before owner destruction");
}

LibplaceboResourcePreparationEvidence CLibplaceboResourcePreparationOwner::Prepare(
    ILibplaceboBackend& backend,
    ILibplaceboFrameImporter& importer,
    std::shared_ptr<const VideoPicture> picture,
    const LibplaceboResourcePreparationIdentity& identity)
{
  LibplaceboResourcePreparationEvidence rejected;
  rejected.identity = identity;
  rejected.importer = importer.Kind();

  if (m_pendingHandoff)
  {
    rejected.status = LibplaceboOperationStatus::CPU_BUSY;
    return rejected;
  }
  if (!m_accepting || m_graphGeneration == 0 || !identity.IsValid() ||
      identity.graphGeneration != m_graphGeneration || !picture)
  {
    rejected.status = LibplaceboOperationStatus::INVALID_REQUEST;
    return rejected;
  }

  if (m_transaction && !m_transaction->CanBeDestroyed())
  {
    rejected.status = LibplaceboOperationStatus::CPU_BUSY;
    return rejected;
  }
  ResetTerminalTransaction();

  try
  {
    m_transaction = std::make_unique<CLibplaceboResourcePreparationTransaction>(backend, importer);
  }
  catch (...)
  {
    rejected.status = LibplaceboOperationStatus::BACKEND_ERROR;
    return rejected;
  }
  m_evidence = m_transaction->Prepare(std::move(picture), identity);
  if (!m_transaction->CanBeDestroyed())
    return *m_evidence;

  const auto result = *m_evidence;
  ResetTerminalTransaction();
  return result;
}

LibplaceboOperationStatus CLibplaceboResourcePreparationOwner::Commit(
    const LibplaceboResourcePreparationIdentity& identity) noexcept
{
  if (!m_accepting || !m_transaction || !m_transaction->Identity() ||
      *m_transaction->Identity() != identity || identity.graphGeneration != m_graphGeneration)
    return LibplaceboOperationStatus::INVALID_REQUEST;
  return m_transaction->Commit();
}

LibplaceboPreparedResourceHandoffResult
CLibplaceboResourcePreparationOwner::TransferToPresentation(
    const LibplaceboResourcePreparationIdentity& identity,
    const VideoPictureIdentity& picture,
    const PresentationResourceLease& presentation)
{
  if (m_pendingHandoff || !m_transaction || !m_transaction->Identity() ||
      *m_transaction->Identity() != identity || identity.graphGeneration != m_graphGeneration)
    return {LibplaceboOperationStatus::INVALID_REQUEST, std::nullopt};

  auto result = m_transaction->TransferToPresentation(identity, picture, presentation);
  if (result.status == LibplaceboOperationStatus::SUCCESS)
    m_pendingHandoff = identity;
  return result;
}

LibplaceboOperationStatus CLibplaceboResourcePreparationOwner::RestoreRejectedHandoff(
    const LibplaceboResourcePreparationIdentity& identity,
    const VideoPictureIdentity& picture,
    const PresentationResourceLease& presentation,
    LibplaceboImportedResourceBundle& imported)
{
  if (!m_pendingHandoff || *m_pendingHandoff != identity || !m_transaction)
    return LibplaceboOperationStatus::INVALID_REQUEST;

  const auto status =
      m_transaction->RestoreRejectedHandoff(identity, picture, presentation, imported);
  if (status == LibplaceboOperationStatus::SUCCESS)
    m_pendingHandoff.reset();
  return status;
}

LibplaceboOperationStatus CLibplaceboResourcePreparationOwner::ConfirmPresentationHandoff(
    const LibplaceboResourcePreparationIdentity& identity) noexcept
{
  if (!m_pendingHandoff || *m_pendingHandoff != identity || !m_transaction)
    return LibplaceboOperationStatus::INVALID_REQUEST;

  const auto status = m_transaction->ConfirmPresentationHandoff(identity);
  if (status == LibplaceboOperationStatus::SUCCESS)
  {
    m_pendingHandoff.reset();
    ResetTerminalTransaction();
  }
  return status;
}

bool CLibplaceboResourcePreparationOwner::IsCommittedFor(
    const VideoPictureIdentity& picture) const noexcept
{
  return m_transaction && m_transaction->State() == LibplaceboResourcePreparationState::COMMITTED &&
         m_transaction->Identity() && m_transaction->Identity()->sourcePicture == picture;
}

bool CLibplaceboResourcePreparationOwner::HasPreparationFor(
    const VideoPictureIdentity& picture) const noexcept
{
  if (m_pendingHandoff && m_pendingHandoff->sourcePicture == picture)
    return true;
  return m_transaction && m_transaction->Identity() &&
         m_transaction->Identity()->sourcePicture == picture &&
         !m_transaction->CanBeDestroyed();
}

LibplaceboOperationStatus CLibplaceboResourcePreparationOwner::Retire()
{
  if (m_pendingHandoff)
    return LibplaceboOperationStatus::CPU_BUSY;
  if (!m_transaction)
    return LibplaceboOperationStatus::SUCCESS;
  const auto status = m_transaction->Abort();
  if (status == LibplaceboOperationStatus::SUCCESS && m_transaction->CanBeDestroyed())
    ResetTerminalTransaction();
  return status;
}

const std::optional<LibplaceboResourcePreparationIdentity>&
CLibplaceboResourcePreparationOwner::Identity() const noexcept
{
  static const std::optional<LibplaceboResourcePreparationIdentity> EMPTY;
  return m_transaction ? m_transaction->Identity() : EMPTY;
}

void CLibplaceboResourcePreparationOwner::ResetTerminalTransaction() noexcept
{
  if (m_transaction && m_transaction->CanBeDestroyed())
    m_transaction.reset();
}

} // namespace KODI::VIDEO::LIBPLACEBO
