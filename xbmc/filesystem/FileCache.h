/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "CacheStrategy.h"
#include "File.h"
#include "IFile.h"
#include "SourceGeneration.h"
#include "SourceOperation.h"
#include "threads/CriticalSection.h"
#include "threads/Thread.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>

using namespace std::chrono_literals;

namespace XFILE
{

  class CFileCache : public IFile, public CThread
  {
  public:
    explicit CFileCache(const unsigned int flags, std::unique_ptr<IFile> source = {});
    ~CFileCache() override;

    // CThread methods
    void Process() override;
    void OnExit() override;
    void StopThread(bool bWait = true) override;

    // IFIle methods
    bool Open(const CURL& url) override;
    void Close() override;
    void SetTransportCancellation(
        const std::shared_ptr<CTransportCancellation>& cancellation) override;
    void RequestCancel() override;
    void Cancel() override;
    bool Exists(const CURL& url) override;
    int Stat(const CURL& url, struct __stat64* buffer) override;

    ssize_t Read(void* lpBuf, size_t uiBufSize) override;

    int64_t Seek(int64_t iFilePosition, int iWhence) override;
    int64_t GetPosition() override;
    int64_t GetLength() override;

    int IoControl(IOControl request, void* param) override;

    IFile *GetFileImp();

    const std::string GetProperty(XFILE::FileProperty type, const std::string &name = "") const override;

    const std::vector<std::string> GetPropertyValues(XFILE::FileProperty type, const std::string& name = "") const override
    {
      return std::vector<std::string>();
    }

  private:
    enum class SourceOperationState
    {
      CLOSED,
      READY,
      SEEKING,
    };

    enum class SourceSeekMode
    {
      EXACT,
      BOUNDED_PREROLL,
      CACHE_REUSE,
      CACHE_SWAP,
    };

    struct SourceSeekPlan
    {
      CSourceGeneration::Token generation;
      SourceOperationIdentity operation;
      int64_t requestedPosition{0};
      int64_t physicalSourcePosition{0};
      int64_t cachePosition{0};
      int64_t cacheEndPosition{0};
      int64_t permittedPreroll{0};
      SourceSeekMode mode{SourceSeekMode::EXACT};
      bool sourceSeekRequired{true};
    };

    static const char* SourceSeekModeName(SourceSeekMode mode) noexcept;

    struct PendingSourceSeek
    {
      SourceSeekPlan plan;
      bool sourceSeekComplete{false};
    };

    struct SourceSeekCompletion
    {
      uint64_t generation{0};
      int64_t result{-1};
    };

    std::unique_ptr<CCacheStrategy> m_pCache;
    int m_seekPossible = 0;
    CFile m_source;
    std::string m_sourcePath;
    CEvent m_seekEvent;
    CEvent m_seekEnded;
    int64_t m_readPos = 0;
    int64_t m_writePos = 0;
    unsigned m_chunkSize = 0;
    uint32_t m_writeRate = 0;
    uint32_t m_writeRateActual = 0;
    uint32_t m_writeRateLowSpeed = 0;
    int64_t m_forwardCacheSize = 0;
    int64_t m_maxForward = 0;
    bool m_bFilling = false;
    std::atomic<int64_t> m_fileSize;
    CSourceGeneration m_sourceGeneration;
    std::mutex m_generationSync;
    SourceOperationState m_sourceOperationState{SourceOperationState::CLOSED};
    std::optional<PendingSourceSeek> m_pendingSourceSeek;
    std::optional<SourceSeekCompletion> m_seekCompletion;
    SourceOperationSequence m_operationSequence;
    unsigned int m_sourceReadRetryAttempt{0};
    unsigned int m_sourceReadRetryLimit{0};
    unsigned int m_n3ReadDiagnosticBudget{0};
    std::shared_ptr<CTransportCancellation> m_transportCancellation;
    unsigned int m_flags;
    CCriticalSection m_sync;
    std::chrono::milliseconds m_processWait{100ms};
  };

}
