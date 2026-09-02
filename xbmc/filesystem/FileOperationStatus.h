/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

namespace XFILE
{

/*! \brief Classification attached to one completed source operation.
 *
 * The byte-counting IFile API remains unchanged. This value is carried by a
 * FileOperationResult together with the operation identity, so it is not a
 * mutable "last operation" status.
 */
enum class FileOperationStatusCode
{
  UNKNOWN,
  SUCCESS,
  END_OF_INPUT,
  CANCELLED,
  STALE,
  RETRYABLE_TRANSPORT_FAILURE,
  TERMINAL_TRANSPORT_FAILURE,
};

struct FileOperationStatus
{
  FileOperationStatusCode code{FileOperationStatusCode::UNKNOWN};
  int transportCode{0};
  long httpResponse{0};
};

inline const char* FileOperationStatusCodeName(FileOperationStatusCode code) noexcept
{
  switch (code)
  {
    case FileOperationStatusCode::SUCCESS:
      return "SUCCESS";
    case FileOperationStatusCode::END_OF_INPUT:
      return "END_OF_INPUT";
    case FileOperationStatusCode::CANCELLED:
      return "CANCELLED";
    case FileOperationStatusCode::STALE:
      return "STALE";
    case FileOperationStatusCode::RETRYABLE_TRANSPORT_FAILURE:
      return "RETRYABLE_TRANSPORT_FAILURE";
    case FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE:
      return "TERMINAL_TRANSPORT_FAILURE";
    case FileOperationStatusCode::UNKNOWN:
    default:
      return "UNKNOWN";
  }
}

} // namespace XFILE
