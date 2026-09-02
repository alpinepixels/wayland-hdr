/*
 *  Copyright (C) 2026 Team Kodi
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#ifndef C_API_ADDONINSTANCE_VFS_OPERATIONS_H
#define C_API_ADDONINSTANCE_VFS_OPERATIONS_H

#include "vfs.h"

#include <stdint.h>

#define KODI_VFS_OPERATIONS_ABI_VERSION 1U

#ifdef __cplusplus
extern "C"
{
#endif /* __cplusplus */

  typedef enum VFS_OPERATION_KIND
  {
    VFS_OPERATION_UNKNOWN = 0,
    VFS_OPERATION_OPEN = 1,
    VFS_OPERATION_READ = 2,
    VFS_OPERATION_SEEK = 3,
  } VFS_OPERATION_KIND;

  typedef enum VFS_OPERATION_RESULT_CLASSIFICATION
  {
    VFS_RESULT_UNKNOWN = 0,
    VFS_RESULT_SUCCESS = 1,
    VFS_RESULT_END_OF_INPUT = 2,
    VFS_RESULT_CANCELLED = 3,
    VFS_RESULT_STALE = 4,
    VFS_RESULT_RETRYABLE_TRANSPORT_FAILURE = 5,
    VFS_RESULT_TERMINAL_TRANSPORT_FAILURE = 6,
  } VFS_OPERATION_RESULT_CLASSIFICATION;

  typedef enum VFS_OPERATION_CALL_RESULT
  {
    VFS_OPERATION_CALL_OK = 0,
    VFS_OPERATION_CALL_INVALID = -1,
  } VFS_OPERATION_CALL_RESULT;

  typedef enum VFS_OPERATION_CANCEL_RESULT
  {
    VFS_CANCEL_ACCEPTED = 0,
    VFS_CANCEL_ALREADY_RETIRED = 1,
    VFS_CANCEL_NOT_FOUND = 2,
    VFS_CANCEL_INVALID = 3,
  } VFS_OPERATION_CANCEL_RESULT;

  typedef enum VFS_OPERATION_CAPABILITY
  {
    VFS_CAP_CANCEL_REQUEST_SUPPORTED = UINT64_C(1) << 0,
    VFS_CAP_ABORT_OPEN = UINT64_C(1) << 1,
    VFS_CAP_ABORT_READ = UINT64_C(1) << 2,
    VFS_CAP_ABORT_SEEK = UINT64_C(1) << 3,
    VFS_CAP_EXACT_SEEK = UINT64_C(1) << 4,
    VFS_CAP_CENTRAL_RETRY_COMPATIBLE = UINT64_C(1) << 5,
  } VFS_OPERATION_CAPABILITY;

  typedef struct VFS_OPERATION_ID
  {
    uint32_t size;
    uint32_t version;
    uint64_t generation;
    uint64_t sequence;
    uint64_t parent;
    uint32_t kind;
    uint32_t reserved;
  } VFS_OPERATION_ID;

  typedef struct VFS_OPERATION_RESULT
  {
    uint32_t size;
    uint32_t version;
    VFS_OPERATION_ID operation;
    int32_t classification;
    int32_t native_error;
    int64_t value;
    int32_t protocol_status;
    int32_t reserved;
  } VFS_OPERATION_RESULT;

  typedef struct VFS_OPERATION_CAPABILITIES
  {
    uint32_t size;
    uint32_t version;
    uint64_t flags;
  } VFS_OPERATION_CAPABILITIES;

  struct AddonInstance_VFSEntry;

  /*
   * The operation table is optional. VFSURL and all strings referenced by it
   * are borrowed for the duration of open_operation(). An addon that performs
   * asynchronous work must copy any URL data it needs after the call returns.
   *
   * The buffer passed to read_operation() is likewise borrowed only for the
   * duration of that call. An addon must use operation-owned storage for
   * asynchronous transport work and copy bytes to this buffer before the call
   * returns. request_cancel() may run concurrently with an operation call;
   * the addon owns the synchronization and retirement of its operation state.
   */

  typedef struct KodiToAddonFuncTable_VFSOperations_V1
  {
    uint32_t size;
    uint32_t version;

    VFS_OPERATION_CALL_RESULT(__cdecl* get_capabilities)(
        const struct AddonInstance_VFSEntry* instance,
        VFS_OPERATION_CAPABILITIES* capabilities);

    VFS_OPERATION_CALL_RESULT(__cdecl* open_operation)(
        const struct AddonInstance_VFSEntry* instance,
        const struct VFSURL* url,
        const VFS_OPERATION_ID* operation,
        VFS_FILE_HANDLE* context,
        VFS_OPERATION_RESULT* result);

    VFS_OPERATION_CALL_RESULT(__cdecl* read_operation)(
        const struct AddonInstance_VFSEntry* instance,
        VFS_FILE_HANDLE context,
        uint8_t* buffer,
        size_t buffer_size,
        const VFS_OPERATION_ID* operation,
        VFS_OPERATION_RESULT* result);

    VFS_OPERATION_CALL_RESULT(__cdecl* seek_operation)(
        const struct AddonInstance_VFSEntry* instance,
        VFS_FILE_HANDLE context,
        int64_t position,
        int whence,
        const VFS_OPERATION_ID* operation,
        VFS_OPERATION_RESULT* result);

    VFS_OPERATION_CANCEL_RESULT(__cdecl* request_cancel)(
        const struct AddonInstance_VFSEntry* instance,
        VFS_FILE_HANDLE context,
        const VFS_OPERATION_ID* operation);
  } KodiToAddonFuncTable_VFSOperations_V1;

  typedef const KodiToAddonFuncTable_VFSOperations_V1*(
      __cdecl* PFN_ADDON_GET_VFS_OPERATIONS)(uint32_t requested_version);

#ifdef __cplusplus
} /* extern "C" */
#endif /* __cplusplus */

#endif /* !C_API_ADDONINSTANCE_VFS_OPERATIONS_H */
