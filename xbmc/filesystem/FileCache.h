/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "CacheStrategy.h"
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
class CTransportCancellation;

/*! \brief Source interface used by CFileCache for backing file access. */
class IFileCacheSource
{
public:
  virtual ~IFileCacheSource() = default;

  virtual bool Open(const CURL& url, unsigned int flags) = 0;
  virtual void Close() = 0;
  virtual ssize_t Read(void* buffer, size_t size) = 0;
  virtual int64_t Seek(int64_t position, int whence) = 0;
  virtual int64_t GetLength() = 0;
  virtual int GetChunkSize() = 0;
  virtual int IoControl(IOControl request, void* param) = 0;
  virtual IFile* GetImplementation() = 0;

  // Transport lifecycle hooks. Sources that do not support cancellation may
  // keep the defaults; CFile-backed sources delegate to IFile/CFile.
  virtual void SetTransportCancellation(
      const std::shared_ptr<CTransportCancellation>& cancellation)
  {
  }
  virtual void RequestCancel() {}
  virtual void Cancel() {}

  // Operation-aware source contract. The default bridge keeps legacy/test
  // sources usable while native sources can publish transport classification.
  virtual bool Open(const CURL& url,
                    const SourceOperationIdentity& operation,
                    FileOperationResult& result);
  virtual ssize_t Read(void* buffer,
                       size_t size,
                       const SourceOperationIdentity& operation,
                       FileOperationResult& result);
  virtual int64_t Seek(int64_t position,
                       int whence,
                       const SourceOperationIdentity& operation,
                       FileOperationResult& result);
};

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

  protected:
    CFileCache(unsigned int flags, std::unique_ptr<IFileCacheSource> source);

  private:
    enum class SourceOperationState
    {
      CLOSED,
      READY,
      SEEKING,
      ALIGNMENT_PENDING,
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

    struct PendingSourceAlignment
    {
      CSourceGeneration::Token generation;
      SourceOperationIdentity operation;
      int64_t sourcePosition{0};
      bool required{true};
      bool requested{false};
    };

    std::unique_ptr<CCacheStrategy> m_pCache;
    int m_seekPossible = 0;
    std::unique_ptr<IFileCacheSource> m_source;
    std::string m_sourcePath;
    bool m_exactHttpTailSeek{false};
    CEvent m_seekEvent;
    CEvent m_seekEnded;
    std::atomic<int> m_seekError{0};
    std::atomic<bool> m_sourcePositionValid{true};
    // Individual observations are shared by the reader, producer and status callers.
    // Exact seek transitions remain serialized by m_generationSync.
    std::atomic<int64_t> m_readPos{0};
    std::atomic<int64_t> m_writePos{0};
    unsigned m_chunkSize = 0;
    std::atomic<uint32_t> m_writeRate{0};
    std::atomic<uint32_t> m_writeRateActual{0};
    std::atomic<uint32_t> m_writeRateLowSpeed{0};
    int64_t m_forwardCacheSize = 0;
    int64_t m_maxForward = 0;
    bool m_bFilling = false;
    std::atomic<int64_t> m_fileSize;
    CSourceGeneration m_sourceGeneration;
    std::mutex m_generationSync;
    SourceOperationState m_sourceOperationState{SourceOperationState::CLOSED};
    std::optional<PendingSourceSeek> m_pendingSourceSeek;
    std::optional<PendingSourceAlignment> m_pendingSourceAlignment;
    std::optional<SourceSeekCompletion> m_seekCompletion;
    SourceOperationSequence m_operationSequence;
    unsigned int m_sourceReadRetryAttempt{0};
    unsigned int m_sourceReadRetryLimit{0};
    unsigned int m_n3ReadDiagnosticBudget{0};
    std::shared_ptr<CTransportCancellation> m_transportCancellation;
    unsigned int m_flags;
    CCriticalSection m_sync;
    std::atomic<std::chrono::milliseconds> m_processWait{100ms};
  };

}
