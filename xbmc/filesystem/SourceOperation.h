/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "FileOperationStatus.h"
#include "SourceGeneration.h"

#include <atomic>
#include <cstdint>

namespace XFILE
{

enum class SourceOperationKind
{
  OPEN,
  READ,
  SEEK,
  RETRY,
  CLOSE,
};

inline const char* SourceOperationKindName(SourceOperationKind kind) noexcept
{
  switch (kind)
  {
    case SourceOperationKind::OPEN:
      return "OPEN";
    case SourceOperationKind::READ:
      return "READ";
    case SourceOperationKind::SEEK:
      return "SEEK";
    case SourceOperationKind::RETRY:
      return "RETRY";
    case SourceOperationKind::CLOSE:
    default:
      return "CLOSE";
  }
}

enum class SourceRetryDecisionKind
{
  RETRY,
  TERMINAL,
  REVOKED,
};

inline const char* SourceRetryDecisionKindName(SourceRetryDecisionKind decision) noexcept
{
  switch (decision)
  {
    case SourceRetryDecisionKind::RETRY:
      return "RETRY";
    case SourceRetryDecisionKind::REVOKED:
      return "REVOKED";
    case SourceRetryDecisionKind::TERMINAL:
    default:
      return "TERMINAL";
  }
}

struct SourceOperationIdentity
{
  CSourceGeneration::Token generation;
  uint64_t sequence{0};
  SourceOperationKind kind{SourceOperationKind::READ};
  uint64_t parent{0};

  [[nodiscard]] bool Matches(const SourceOperationIdentity& other) const noexcept
  {
    return generation.IsValid() && other.generation.IsValid() &&
           generation.Value() == other.generation.Value() && sequence == other.sequence &&
           kind == other.kind && parent == other.parent;
  }
};

struct FileOperationResult
{
  SourceOperationIdentity operation;
  FileOperationStatus status;
};

struct SourceRetryDecision
{
  CSourceGeneration::Token generation;
  SourceOperationIdentity failedOperation;
  SourceOperationIdentity operation;
  unsigned int attempt{0};
  FileOperationStatusCode classification{FileOperationStatusCode::UNKNOWN};
  SourceRetryDecisionKind decision{SourceRetryDecisionKind::TERMINAL};
  unsigned int backoffMs{0};
  bool authorityCurrent{false};
};

inline void SetOperationResult(FileOperationResult& result,
                               const SourceOperationIdentity& operation,
                               FileOperationStatus status)
{
  result.operation = operation;
  result.status = status;
}

class SourceOperationSequence final
{
public:
  SourceOperationIdentity Next(const CSourceGeneration::Token& generation,
                               SourceOperationKind kind,
                               uint64_t parent = 0) noexcept
  {
    uint64_t sequence = m_next.fetch_add(1, std::memory_order_relaxed);
    if (sequence == 0)
      sequence = m_next.fetch_add(1, std::memory_order_relaxed);
    return {generation, sequence, kind, parent};
  }

private:
  std::atomic<uint64_t> m_next{1};
};

} // namespace XFILE
