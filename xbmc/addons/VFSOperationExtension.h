/*
 *  Copyright (C) 2026 Team Kodi
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "addons/kodi-dev-kit/include/kodi/c-api/addon-instance/vfs_operations.h"
#include "filesystem/SourceOperation.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace ADDON
{

class CVFSOperationExtension final
{
public:
  CVFSOperationExtension(const KodiToAddonFuncTable_VFSOperations_V1* table,
                         const AddonInstance_VFSEntry* instance)
    : m_table(table), m_instance(instance)
  {
    if (!IsTableCompatible(table) || !table->get_capabilities)
      return;

    VFS_OPERATION_CAPABILITIES capabilities{};
    capabilities.size = sizeof(capabilities);
    capabilities.version = KODI_VFS_OPERATIONS_ABI_VERSION;
    if (table->get_capabilities(instance, &capabilities) != VFS_OPERATION_CALL_OK ||
        capabilities.size < sizeof(capabilities) ||
        capabilities.version != KODI_VFS_OPERATIONS_ABI_VERSION)
      return;

    constexpr uint64_t knownCapabilities =
        VFS_CAP_CANCEL_REQUEST_SUPPORTED | VFS_CAP_ABORT_OPEN | VFS_CAP_ABORT_READ |
        VFS_CAP_ABORT_SEEK | VFS_CAP_EXACT_SEEK | VFS_CAP_CENTRAL_RETRY_COMPATIBLE;
    capabilities.flags &= knownCapabilities;
    constexpr uint64_t abortCapabilities =
        VFS_CAP_ABORT_OPEN | VFS_CAP_ABORT_READ | VFS_CAP_ABORT_SEEK;
    if ((capabilities.flags & abortCapabilities) != 0 &&
        (capabilities.flags & VFS_CAP_CANCEL_REQUEST_SUPPORTED) == 0)
      return;

    if (!table->open_operation || !table->read_operation)
      return;
    if ((capabilities.flags & (VFS_CAP_EXACT_SEEK | VFS_CAP_ABORT_SEEK)) != 0 &&
        (!HasField(table, offsetof(KodiToAddonFuncTable_VFSOperations_V1, seek_operation),
                   sizeof(table->seek_operation)) ||
         !table->seek_operation))
      return;
    if ((capabilities.flags & VFS_CAP_CANCEL_REQUEST_SUPPORTED) != 0 &&
        (!HasField(table, offsetof(KodiToAddonFuncTable_VFSOperations_V1, request_cancel),
                   sizeof(table->request_cancel)) ||
         !table->request_cancel))
      return;

    m_capabilities = capabilities;
    m_selected = true;
  }

  [[nodiscard]] bool IsSelected() const noexcept { return m_selected; }
  [[nodiscard]] const VFS_OPERATION_CAPABILITIES& Capabilities() const noexcept
  {
    return m_capabilities;
  }

  bool Open(const CURL& url,
            const XFILE::SourceOperationIdentity& operation,
            XFILE::FileOperationResult& result,
            VFS_FILE_HANDLE& context) const;

  ssize_t Read(VFS_FILE_HANDLE context,
               void* buffer,
               size_t bufferSize,
               const XFILE::SourceOperationIdentity& operation,
               XFILE::FileOperationResult& result) const;

  int64_t Seek(VFS_FILE_HANDLE context,
               int64_t position,
               int whence,
               const XFILE::SourceOperationIdentity& operation,
               XFILE::FileOperationResult& result) const;

  VFS_OPERATION_CANCEL_RESULT Cancel(
      VFS_FILE_HANDLE context,
      const XFILE::SourceOperationIdentity& operation) const;

private:
  static bool HasField(const KodiToAddonFuncTable_VFSOperations_V1* table,
                       size_t offset,
                       size_t fieldSize) noexcept
  {
    return table && table->size >= offset && table->size - offset >= fieldSize;
  }

  static bool IsTableCompatible(const KodiToAddonFuncTable_VFSOperations_V1* table) noexcept
  {
    if (!table || table->version != KODI_VFS_OPERATIONS_ABI_VERSION)
      return false;

    return HasField(table, offsetof(KodiToAddonFuncTable_VFSOperations_V1, get_capabilities),
                    sizeof(table->get_capabilities)) &&
           HasField(table, offsetof(KodiToAddonFuncTable_VFSOperations_V1, open_operation),
                    sizeof(table->open_operation)) &&
           HasField(table, offsetof(KodiToAddonFuncTable_VFSOperations_V1, read_operation),
                    sizeof(table->read_operation));
  }

  static VFS_OPERATION_ID ToVfsOperation(
      const XFILE::SourceOperationIdentity& operation) noexcept;

  static bool IsResultValid(const VFS_OPERATION_RESULT& result,
                            const VFS_OPERATION_ID& operation) noexcept;

  static XFILE::FileOperationStatus ToFileStatus(
      const VFS_OPERATION_RESULT& result) noexcept;

  const KodiToAddonFuncTable_VFSOperations_V1* m_table{nullptr};
  const AddonInstance_VFSEntry* m_instance{nullptr};
  VFS_OPERATION_CAPABILITIES m_capabilities{};
  bool m_selected{false};
};

} // namespace ADDON
