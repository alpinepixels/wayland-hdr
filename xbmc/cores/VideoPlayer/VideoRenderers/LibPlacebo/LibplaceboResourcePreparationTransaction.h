/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboFrameImporter.h"

#include <memory>
#include <optional>

class VideoPicture;

namespace KODI::VIDEO::LIBPLACEBO
{

enum class LibplaceboResourcePreparationState
{
  EMPTY,
  PREPARED,
  COMMITTED,
  TRANSFERRED,
  RETIRE_PENDING,
  ABORTED,
  REJECTED,
};

//! A prepared import handed to the normal presentation owner exactly once.
//! The bundle's resource identity has already been rebound to the admitted presentation lease.
struct LibplaceboPreparedResourceHandoff
{
  LibplaceboResourcePreparationIdentity preparation;
  LibplaceboImportedResourceBundle imported;
};

struct LibplaceboPreparedResourceHandoffResult
{
  LibplaceboOperationStatus status{LibplaceboOperationStatus::INVALID_REQUEST};
  std::optional<LibplaceboPreparedResourceHandoff> handoff;
};

struct LibplaceboResourcePreparationEvidence
{
  LibplaceboOperationStatus status{LibplaceboOperationStatus::INVALID_REQUEST};
  LibplaceboResourcePreparationIdentity identity;
  LibplaceboFrameImporterKind importer{LibplaceboFrameImporterKind::UNKNOWN};
  std::optional<LibplaceboImportedResourceLayout> importedLayout;
  std::optional<LibplaceboExternalImageLayout> externalLayout;

  [[nodiscard]] bool IsQualified() const noexcept
  {
    return status == LibplaceboOperationStatus::SUCCESS && identity.IsValid() &&
           importer != LibplaceboFrameImporterKind::UNKNOWN && importedLayout &&
           importedLayout->IsStructurallyValid();
  }
};

//! Owns one unpublished import until explicit commit or importer retirement.
//!
//! Calls that import or retire native resources must run on the renderer owner's serialized
//! execution context. This object never allocates a render slot or submits presentation work.
class CLibplaceboResourcePreparationTransaction final
{
public:
  CLibplaceboResourcePreparationTransaction(ILibplaceboBackend& backend,
                                             ILibplaceboFrameImporter& importer);
  ~CLibplaceboResourcePreparationTransaction();

  CLibplaceboResourcePreparationTransaction(const CLibplaceboResourcePreparationTransaction&) =
      delete;
  CLibplaceboResourcePreparationTransaction& operator=(
      const CLibplaceboResourcePreparationTransaction&) = delete;

  [[nodiscard]] LibplaceboResourcePreparationEvidence Prepare(
      std::shared_ptr<const VideoPicture> picture,
      const LibplaceboResourcePreparationIdentity& identity);
  [[nodiscard]] LibplaceboOperationStatus Commit() noexcept;
  //! Move the committed import to the existing presentation owner. This does not submit or
  //! publish a frame; the caller must already hold the normal exact presentation authorization.
  [[nodiscard]] LibplaceboPreparedResourceHandoffResult TransferToPresentation(
      const LibplaceboResourcePreparationIdentity& expectedPreparation,
      const VideoPictureIdentity& expectedPicture,
      const PresentationResourceLease& presentation);
  //! Return a rejected, not-yet-attached handoff to this owner for retirement.
  [[nodiscard]] LibplaceboOperationStatus RestoreRejectedHandoff(
      const LibplaceboResourcePreparationIdentity& expectedPreparation,
      const VideoPictureIdentity& expectedPicture,
      const PresentationResourceLease& presentation,
      LibplaceboImportedResourceBundle& imported);
  //! Release the source-picture hold after the presentation slot accepts the bundle.
  [[nodiscard]] LibplaceboOperationStatus ConfirmPresentationHandoff(
      const LibplaceboResourcePreparationIdentity& expectedPreparation) noexcept;
  [[nodiscard]] LibplaceboOperationStatus Abort();
  //! Borrow the committed bundle while this transaction and its renderer owner remain alive.
  //! This does not grant presentation ownership or transfer importer retirement responsibility.
  [[nodiscard]] const LibplaceboImportedResourceBundle* CommittedResource() const noexcept;
  [[nodiscard]] bool CanBeDestroyed() const noexcept;

  [[nodiscard]] LibplaceboResourcePreparationState State() const noexcept { return m_state; }
  [[nodiscard]] LibplaceboFrameImporterKind ImporterKind() const noexcept
  {
    return m_importer.Kind();
  }
  [[nodiscard]] const std::optional<LibplaceboResourcePreparationIdentity>& Identity() const
      noexcept
  {
    return m_identity;
  }

private:
  ILibplaceboBackend& m_backend;
  ILibplaceboFrameImporter& m_importer;
  std::shared_ptr<const VideoPicture> m_picture;
  std::optional<LibplaceboResourcePreparationIdentity> m_identity;
  std::optional<LibplaceboImportedResourceBundle> m_imported;
  LibplaceboResourcePreparationState m_state{LibplaceboResourcePreparationState::EMPTY};
};

} // namespace KODI::VIDEO::LIBPLACEBO
