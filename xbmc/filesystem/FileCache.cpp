/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileCache.h"

#include "CircularCache.h"
#include "File.h"
#include "ServiceBroker.h"
#include "TransportCancellation.h"
#include "URL.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "threads/Thread.h"
#include "utils/log.h"

#include <mutex>

#if !defined(TARGET_WINDOWS)
#include "platform/posix/ConvUtils.h"
#endif

#include <algorithm>
#include <cassert>
#include <inttypes.h>
#include <memory>
#include <stdexcept>

#ifdef TARGET_POSIX
#include "platform/posix/ConvUtils.h"
#endif

using namespace XFILE;

namespace
{
constexpr unsigned int N3_READ_DIAGNOSTIC_BUDGET{8};

}

const char* CFileCache::SourceSeekModeName(SourceSeekMode mode) noexcept
{
  switch (mode)
  {
    case SourceSeekMode::EXACT:
      return "EXACT";
    case SourceSeekMode::BOUNDED_PREROLL:
      return "BOUNDED_PREROLL";
    case SourceSeekMode::CACHE_REUSE:
      return "CACHE_REUSE";
    case SourceSeekMode::CACHE_SWAP:
    default:
      return "CACHE_SWAP";
  }
}

namespace
{
class CFileCacheSource final : public IFileCacheSource
{
public:
  CFileCacheSource() : m_file(std::make_unique<CFile>()) {}
  explicit CFileCacheSource(std::unique_ptr<CFile> file) : m_file(std::move(file))
  {
    if (!m_file)
      throw std::invalid_argument("FileCache source wrapper must not be null");
  }

  bool Open(const CURL& url, unsigned int flags) override { return m_file->Open(url.Get(), flags); }
  void Close() override { m_file->Close(); }
  ssize_t Read(void* buffer, size_t size) override { return m_file->Read(buffer, size); }
  int64_t Seek(int64_t position, int whence) override { return m_file->Seek(position, whence); }
  int64_t GetLength() override { return m_file->GetLength(); }
  int GetChunkSize() override { return m_file->GetChunkSize(); }
  int IoControl(IOControl request, void* param) override { return m_file->IoControl(request, param); }
  IFile* GetImplementation() override { return m_file->GetImplementation(); }

  void SetTransportCancellation(
      const std::shared_ptr<CTransportCancellation>& cancellation) override
  {
    m_file->SetTransportCancellation(cancellation);
  }
  void RequestCancel() override { m_file->RequestCancel(); }
  void Cancel() override { m_file->Cancel(); }

  bool Open(const CURL& url,
            const SourceOperationIdentity& operation,
            FileOperationResult& result) override
  {
    return m_file->Open(url, operation, result);
  }
  ssize_t Read(void* buffer,
               size_t size,
               const SourceOperationIdentity& operation,
               FileOperationResult& result) override
  {
    return m_file->Read(buffer, size, operation, result);
  }
  int64_t Seek(int64_t position,
               int whence,
               const SourceOperationIdentity& operation,
               FileOperationResult& result) override
  {
    return m_file->Seek(position, whence, operation, result);
  }

private:
  std::unique_ptr<CFile> m_file;
};
} // namespace

bool IFileCacheSource::Open(const CURL& url,
                            const SourceOperationIdentity& operation,
                            FileOperationResult& result)
{
  if (!operation.generation.IsCurrent())
  {
    SetOperationResult(result, operation, {FileOperationStatusCode::STALE, 0, 0});
    return false;
  }

  SetLastError(0);
  const bool opened = Open(url, READ_NO_CACHE | READ_TRUNCATED | READ_NO_BUFFER);
  const int error = opened ? 0 : (GetLastError() != 0 ? GetLastError() : EIO);
  if (!operation.generation.IsCurrent())
  {
    SetOperationResult(result, operation, {FileOperationStatusCode::STALE, error, 0});
    return false;
  }
  SetOperationResult(result, operation,
                     {opened ? FileOperationStatusCode::SUCCESS
                             : FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE,
                      error, 0});
  return opened;
}

ssize_t IFileCacheSource::Read(void* buffer,
                               size_t size,
                               const SourceOperationIdentity& operation,
                               FileOperationResult& result)
{
  if (!operation.generation.IsCurrent())
  {
    SetOperationResult(result, operation, {FileOperationStatusCode::STALE, 0, 0});
    return -1;
  }

  SetLastError(0);
  const ssize_t bytes = Read(buffer, size);
  const int error = bytes < 0 ? (GetLastError() != 0 ? GetLastError() : EIO) : 0;
  if (!operation.generation.IsCurrent())
  {
    SetOperationResult(result, operation, {FileOperationStatusCode::STALE, error, 0});
    return -1;
  }
  const auto code = bytes > 0 ? FileOperationStatusCode::SUCCESS
                              : (bytes == 0 ? FileOperationStatusCode::END_OF_INPUT
                                            : FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE);
  SetOperationResult(result, operation, {code, error, 0});
  return bytes;
}

int64_t IFileCacheSource::Seek(int64_t position,
                               int whence,
                               const SourceOperationIdentity& operation,
                               FileOperationResult& result)
{
  if (!operation.generation.IsCurrent())
  {
    SetOperationResult(result, operation, {FileOperationStatusCode::STALE, 0, 0});
    return -1;
  }

  SetLastError(0);
  const int64_t resolved = Seek(position, whence);
  int error = resolved < 0 ? GetLastError() : 0;
  if (resolved >= 0 && whence == SEEK_SET && resolved != position)
    error = EIO;
  if (resolved < 0 && error == 0)
    error = EIO;
  if (!operation.generation.IsCurrent())
  {
    SetOperationResult(result, operation, {FileOperationStatusCode::STALE, error, 0});
    return -1;
  }
  const bool success = resolved >= 0 && (whence != SEEK_SET || resolved == position);
  SetOperationResult(result, operation,
                     {success ? FileOperationStatusCode::SUCCESS
                              : FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE,
                      error, 0});
  return resolved;
}

class CWriteRate
{
public:
  CWriteRate() : m_stamp(std::chrono::steady_clock::now()), m_time(std::chrono::milliseconds(0))
  {
    m_pos   = 0;
    m_size = 0;
  }

  void Reset(int64_t pos, bool bResetAll = true)
  {
    m_stamp = std::chrono::steady_clock::now();
    m_pos   = pos;

    if (bResetAll)
    {
      m_size  = 0;
      m_time = std::chrono::milliseconds(0);
    }
  }

  uint32_t Rate(int64_t pos, uint32_t time_bias = 0)
  {
    auto ts = std::chrono::steady_clock::now();

    m_size += (pos - m_pos);
    m_time += std::chrono::duration_cast<std::chrono::milliseconds>(ts - m_stamp);
    m_pos = pos;
    m_stamp = ts;

    if (m_time == std::chrono::milliseconds(0))
      return 0;

    return static_cast<uint32_t>(1000 * (m_size / (m_time.count() + time_bias)));
  }

private:
  std::chrono::time_point<std::chrono::steady_clock> m_stamp;
  int64_t  m_pos;
  std::chrono::milliseconds m_time;
  int64_t  m_size;
};

CFileCache::CFileCache(const unsigned int flags, std::unique_ptr<IFile> source)
  : CFileCache(flags,
               source ? std::make_unique<CFileCacheSource>(
                            std::unique_ptr<CFile>(new CFile(std::move(source))))
                      : std::make_unique<CFileCacheSource>())
{
}

CFileCache::CFileCache(unsigned int flags, std::unique_ptr<IFileCacheSource> source)
  : CThread("FileCache"),
    m_source(std::move(source)),
    m_fileSize(0),
    m_transportCancellation(std::make_shared<CTransportCancellation>()),
    m_flags(flags)
{
  if (!m_source)
    throw std::invalid_argument("FileCache source must not be null");
}

CFileCache::~CFileCache()
{
  Close();
}

IFile *CFileCache::GetFileImp()
{
  return m_source->GetImplementation();
}

void CFileCache::SetTransportCancellation(
    const std::shared_ptr<CTransportCancellation>& cancellation)
{
  m_transportCancellation =
      cancellation ? cancellation : std::make_shared<CTransportCancellation>();
  m_source->SetTransportCancellation(m_transportCancellation);
}

void CFileCache::Cancel()
{
  if (m_transportCancellation)
    m_transportCancellation->Cancel();
  m_source->Cancel();
}

void CFileCache::RequestCancel()
{
  CLog::Log(LOGDEBUG, "NETN8 CANCEL generation={} reason=transport source=<{}>",
            m_sourceGeneration.Current().Value(), m_sourcePath);
  if (m_transportCancellation)
    m_transportCancellation->Cancel();
  m_source->RequestCancel();
}

bool CFileCache::Open(const CURL& url)
{
  Close();
  CSourceGeneration::Token generation;
  {
    std::lock_guard lock(m_generationSync);
    generation = m_sourceGeneration.Advance();
  }
  m_transportCancellation->Reset();

  std::unique_lock lock(m_sync);

  m_sourcePath = url.GetRedacted();
  m_exactHttpTailSeek = url.IsProtocol("http") || url.IsProtocol("https");
  m_n3ReadDiagnosticBudget = N3_READ_DIAGNOSTIC_BUDGET;

  const auto openOperation = m_operationSequence.Next(generation, SourceOperationKind::OPEN);
  CLog::Log(LOGDEBUG, "NETN3 OPEN generation={} source=<{}>", generation.Value(), m_sourcePath);
  CLog::Log(LOGDEBUG, "NETN8 OPEN generation={} operation={} source=<{}>", generation.Value(),
            openOperation.sequence, m_sourcePath);
  CLog::Log(LOGDEBUG, "CFileCache::{} - <{}> opening", __FUNCTION__, m_sourcePath);

  // Opening the source file.
  // The READ_NO_CACHE and READ_NO_BUFFER flags are required to avoid create other instances of
  // FileCache or StreamBuffer since CFile::Open is called again in loop
  m_source->SetTransportCancellation(m_transportCancellation);
  FileOperationResult openResult;
  if (!m_source->Open(CURL(url.Get()), openOperation, openResult))
  {
    CLog::Log(LOGERROR, "CFileCache::{} - <{}> failed to open", __FUNCTION__, m_sourcePath);
    Close();
    return false;
  }
  m_seekError = 0;
  m_sourcePositionValid = true;

  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  if (!settings)
    return false;

  const unsigned int cacheMemSize =
      settings->GetInt(CSettings::SETTING_FILECACHE_MEMORYSIZE) * 1024 * 1024;

  m_source->IoControl(IOControl::SET_CACHE, this);

  // FileCache is the retry authority for operation-aware sources. Backends may
  // still retain reconnect state and error classification, but must not run a
  // hidden retry loop underneath this generation owner.
  bool retry = false;
  m_source->IoControl(IOControl::SET_RETRY, &retry);

  // check if source can seek
  m_seekPossible = m_source->IoControl(IOControl::SEEK_POSSIBLE, NULL);

  // Determine the best chunk size we can use
  m_chunkSize = CFile::DetermineChunkSize(m_source->GetChunkSize(),
                                          settings->GetInt(CSettings::SETTING_FILECACHE_CHUNKSIZE));
  CLog::Log(LOGDEBUG,
            "CFileCache::{} - <{}> source chunk size is {}, setting cache chunk size to {}",
            __FUNCTION__, m_sourcePath, m_source->GetChunkSize(), m_chunkSize);

  m_fileSize = m_source->GetLength();

  if (!m_pCache)
  {
    if (cacheMemSize == 0)
    {
      // Use cache on disk
      m_pCache = std::make_unique<CSimpleFileCache>();
      m_forwardCacheSize = 0;
      m_maxForward = m_fileSize;
    }
    else
    {
      size_t cacheSize;
      if (m_fileSize > 0 && m_fileSize < cacheMemSize && !(m_flags & READ_AUDIO_VIDEO))
      {
        // Cap cache size by filesize, but not for audio/video files as those may grow.
        // We don't need to take into account READ_MULTI_STREAM here as that's only used for audio/video
        cacheSize = m_fileSize;

        // Cap chunk size by cache size
        if (m_chunkSize > cacheSize)
          m_chunkSize = cacheSize;
      }
      else
      {
        cacheSize = cacheMemSize;

        // NOTE: READ_MULTI_STREAM is only used with READ_AUDIO_VIDEO
        if (m_flags & READ_MULTI_STREAM)
        {
          // READ_MULTI_STREAM requires double buffering, so use half the amount of memory for each buffer
          cacheSize /= 2;
        }

        // Make sure cache can at least hold 2 chunks
        if (cacheSize < m_chunkSize * 2)
          cacheSize = m_chunkSize * 2;
      }

      if (m_flags & READ_MULTI_STREAM)
        CLog::Log(LOGDEBUG, "CFileCache::{} - <{}> using double memory cache each sized {} bytes",
                  __FUNCTION__, m_sourcePath, cacheSize);
      else
        CLog::Log(LOGDEBUG, "CFileCache::{} - <{}> using single memory cache sized {} bytes",
                  __FUNCTION__, m_sourcePath, cacheSize);

      const size_t back = cacheSize / 4;
      const size_t front = cacheSize - back;

      m_pCache = std::make_unique<CCircularCache>(front, back);
      m_forwardCacheSize = front;
      m_maxForward = m_forwardCacheSize;
    }

    if (m_flags & READ_MULTI_STREAM)
    {
      // If READ_MULTI_STREAM flag is set: Double buffering is required
      m_pCache = std::make_unique<CDoubleCache>(m_pCache.release());
    }
  }

  // open cache strategy
  if (!m_pCache || m_pCache->Open() != CACHE_RC_OK)
  {
    CLog::Log(LOGERROR, "CFileCache::{} - <{}> failed to open cache", __FUNCTION__, m_sourcePath);
    Close();
    return false;
  }

  m_readPos = 0;
  m_writePos = 0;
  m_writeRate = 1024 * 1024;
  m_writeRateActual = 0;
  m_writeRateLowSpeed = 0;
  m_sourceReadRetryAttempt = 0;
  m_bFilling = true;
  m_seekEvent.Reset();
  m_seekEnded.Reset();
  CLog::Log(LOGDEBUG, "NETN8 READ diagnostics budget={} source=<{}>",
            N3_READ_DIAGNOSTIC_BUDGET, m_sourcePath);

  bool openGenerationIsCurrent;
  {
    std::lock_guard generationLock(m_generationSync);
    openGenerationIsCurrent = generation.IsCurrent();
    if (openGenerationIsCurrent)
    {
      m_sourceOperationState = SourceOperationState::READY;
      m_pendingSourceSeek.reset();
      m_pendingSourceAlignment.reset();
      m_seekCompletion.reset();
    }
  }
  if (!openGenerationIsCurrent)
  {
    lock.unlock();
    Close();
    return false;
  }

  CThread::Create(false);

  return true;
}

void CFileCache::Process()
{
  if (!m_pCache)
  {
    CLog::Log(LOGERROR, "CFileCache::{} - <{}> sanity failed. no cache strategy", __FUNCTION__,
              m_sourcePath);
    return;
  }

  // create our read buffer
  std::unique_ptr<char[]> buffer(new char[m_chunkSize]);
  if (buffer == nullptr)
  {
    CLog::Log(LOGERROR, "CFileCache::{} - <{}> failed to allocate read buffer", __FUNCTION__,
              m_sourcePath);
    return;
  }

  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  if (!settings)
    return;

  float readFactor = settings->GetInt(CSettings::SETTING_FILECACHE_READFACTOR) / 100.0f;
  m_sourceReadRetryLimit = static_cast<unsigned int>(std::max(
      0, CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_curlretries));

  const bool useAdaptativeReadFactor = (readFactor < 1.0f);

  CWriteRate limiter;
  CWriteRate average;

  uint64_t nextReadParent{0};
  while (!m_bStop)
  {
    // Update filesize
    m_fileSize = m_source->GetLength();

    // The event only wakes the worker. The pending request is the authoritative
    // state, so a seek remains serviceable even if the wakeup races with EOF.
    std::optional<PendingSourceSeek> pendingSourceSeek;
    {
      std::lock_guard generationLock(m_generationSync);
      if (m_pendingSourceSeek)
      {
        pendingSourceSeek = m_pendingSourceSeek;
        m_seekEvent.Reset();
      }
    }

    if (pendingSourceSeek)
    {
      const auto& plan = pendingSourceSeek->plan;
      const auto generation = plan.generation;
      const int64_t requestedPosition = plan.requestedPosition;
      const uint64_t seekOperation = plan.operation.sequence;

      if (!pendingSourceSeek->sourceSeekComplete)
      {
        {
          std::lock_guard generationLock(m_generationSync);
          if (!generation.IsCurrent() || !m_pendingSourceSeek ||
              m_pendingSourceSeek->plan.operation.sequence != seekOperation)
            continue;

          // The worker owns source operations. Reaching this boundary proves
          // the invalidated operation has returned, so its sticky cancellation
          // authority can be reset for this new generation.
          m_transportCancellation->Reset();
          m_source->SetTransportCancellation(m_transportCancellation);
          m_sourceOperationState = SourceOperationState::SEEKING;
          // EOF belongs to the old source position. A pending seek creates a new
          // source position and must make the cache readable again first.
          m_pCache->ClearEndOfInput();
        }

        CLog::Log(LOGDEBUG,
                  "NETN3 SEEK dispatch operationGeneration={} target={} sourcePosition={} "
                  "requestedPosition={} mode={} source=<{}>",
                  generation.Value(), plan.physicalSourcePosition, plan.physicalSourcePosition,
                  requestedPosition, SourceSeekModeName(plan.mode), m_sourcePath);
        CLog::Log(LOGDEBUG,
                  "NETN8 SEEK generation={} operation={} requestedPosition={} sourcePosition={} "
                  "mode={} boundedPreroll={} source=<{}>",
                  generation.Value(), seekOperation, requestedPosition, plan.physicalSourcePosition,
                  SourceSeekModeName(plan.mode), plan.permittedPreroll,
                  m_sourcePath);

        int64_t sourceSeekResult = plan.physicalSourcePosition;
        bool sourceSeekFailed = false;
        int sourceSeekError = 0;
        if (plan.sourceSeekRequired)
        {
          unsigned int sourceSeekAttempt{0};
          SourceOperationIdentity attemptOperation = plan.operation;
          FileOperationStatus sourceStatus{FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE,
                                           0, 0};
          while (true)
          {
            FileOperationResult sourceResult;
            sourceSeekResult = m_source->Seek(plan.physicalSourcePosition, SEEK_SET,
                                             attemptOperation, sourceResult);
            sourceStatus = sourceResult.operation.Matches(attemptOperation)
                               ? sourceResult.status
                               : FileOperationStatus{FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE,
                                                     0, 0};
            if (sourceSeekResult == plan.physicalSourcePosition ||
                sourceStatus.code != FileOperationStatusCode::RETRYABLE_TRANSPORT_FAILURE ||
                sourceSeekAttempt >= m_sourceReadRetryLimit || !generation.IsCurrent() ||
                (m_transportCancellation && m_transportCancellation->IsCancelled()))
              break;

            ++sourceSeekAttempt;
            const auto retryOperation =
                m_operationSequence.Next(generation, SourceOperationKind::RETRY,
                                         attemptOperation.sequence);
            const auto physicalSeekOperation =
                m_operationSequence.Next(generation, SourceOperationKind::SEEK,
                                         retryOperation.sequence);
            const SourceRetryDecision decision{generation,
                                               attemptOperation,
                                               retryOperation,
                                               sourceSeekAttempt,
                                               sourceStatus.code,
                                               SourceRetryDecisionKind::RETRY,
                                               0,
                                               true};
            CLog::Log(LOGWARNING,
                      "NETN4 RETRY generation={} operation={} parent={} kind=SEEK attempt={} "
                      "classification={} transportCode={} httpResponse={} owner=SOURCE_OPERATION "
                      "decision={} backoffMs={} authority={} source=<{}>",
                      decision.generation.Value(), decision.operation.sequence,
                      decision.failedOperation.sequence, decision.attempt,
                      FileOperationStatusCodeName(decision.classification),
                      sourceStatus.transportCode, sourceStatus.httpResponse,
                      SourceRetryDecisionKindName(decision.decision), decision.backoffMs,
                      decision.authorityCurrent ? "current" : "stale", m_sourcePath);
            CLog::Log(LOGDEBUG,
                      "NETN8 SEEK recovery generation={} operation={} parent={} kind={} "
                      "requestedPosition={} sourcePosition={} source=<{}>",
                      generation.Value(), physicalSeekOperation.sequence,
                      physicalSeekOperation.parent,
                      SourceOperationKindName(physicalSeekOperation.kind), requestedPosition,
                      plan.physicalSourcePosition, m_sourcePath);
            attemptOperation = physicalSeekOperation;
          }
          if (!generation.IsCurrent())
          {
            const auto currentGeneration = m_sourceGeneration.Current();
            CLog::Log(LOGDEBUG,
                      "NETN3 SEEK completion operationGeneration={} currentGeneration={} "
                      "stale=true action=reject target={} result={} source=<{}>",
                      generation.Value(), currentGeneration.Value(), plan.physicalSourcePosition,
                      sourceSeekResult,
                      m_sourcePath);
            continue;
          }
          if (sourceSeekResult != plan.physicalSourcePosition)
          {
            sourceSeekError = sourceStatus.transportCode != 0 ? sourceStatus.transportCode
                                                              : GetLastError();
            if (sourceSeekError == 0)
              sourceSeekError = EIO;
            sourceSeekFailed = true;
          }
        }

        if (sourceSeekFailed)
        {
          std::lock_guard generationLock(m_generationSync);
          if (!generation.IsCurrent() || !m_pendingSourceSeek ||
              m_pendingSourceSeek->plan.operation.sequence != seekOperation)
            continue;

          // A failed physical seek makes the source cursor uncertain. Restore
          // the cache cursor to the last reader-visible position, allow already
          // cached bytes to drain, and prevent any ordinary source read until a
          // later explicit seek re-establishes the physical position.
          const bool completeReset = m_pCache->Reset(m_readPos);
          m_writePos = m_pCache->CachedDataEndPos();
          average.Reset(m_writePos, completeReset);
          limiter.Reset(m_writePos);
          if (completeReset)
          {
            m_bFilling = true;
            m_writeRateLowSpeed = 0;
          }
          SetLastError(sourceSeekError);
          CLog::Log(LOGERROR, "CFileCache::{} - <{}> error {} seeking. Seek returned {}",
                    __FUNCTION__, m_sourcePath, sourceSeekError, sourceSeekResult);
          m_seekPossible = m_source->IoControl(IOControl::SEEK_POSSIBLE, nullptr);
          m_seekError = sourceSeekError;
          m_sourcePositionValid = false;
          m_pCache->EndOfInput();

          m_sourceOperationState = SourceOperationState::READY;
          m_pendingSourceSeek.reset();
          m_seekCompletion = SourceSeekCompletion{generation.Value(), -1};
          m_seekEnded.Set();
          continue;
        }

        std::lock_guard generationLock(m_generationSync);
        if (!generation.IsCurrent() || !m_pendingSourceSeek ||
            m_pendingSourceSeek->plan.operation.sequence != seekOperation)
          continue;

        const bool bCompleteReset = m_pCache->Reset(plan.cachePosition);
        m_readPos = plan.cachePosition;
        m_writePos = m_pCache->CachedDataEndPos();
        // Reset may activate the other cache, whose EOF belongs to its old
        // source position. Clear EOF on the selected cache, not just the
        // cache that was active before the seek.
        m_pCache->ClearEndOfInput();

        const bool sourcePositionAligned =
            (!plan.sourceSeekRequired || m_writePos == plan.physicalSourcePosition) &&
            (plan.mode != SourceSeekMode::CACHE_SWAP || m_writePos == m_fileSize);
        if (!sourcePositionAligned)
        {
          CLog::Log(LOGERROR,
                    "NETN8 SEEK plan execution misaligned generation={} operation={} mode={} "
                    "sourcePosition={} cacheWritePosition={} fileSize={} source=<{}>",
                    generation.Value(), seekOperation, SourceSeekModeName(plan.mode),
                    plan.physicalSourcePosition, m_writePos.load(), m_fileSize, m_sourcePath);
          m_seekError = EIO;
          m_sourcePositionValid = false;
          m_pCache->EndOfInput();
          m_sourceOperationState = SourceOperationState::READY;
          m_pendingSourceSeek.reset();
          m_seekCompletion = SourceSeekCompletion{generation.Value(), -1};
          m_seekEnded.Set();
          continue;
        }
        m_seekError = 0;
        m_sourcePositionValid = true;
        m_pendingSourceSeek->sourceSeekComplete = true;
        m_sourceOperationState = SourceOperationState::READY;
        average.Reset(m_writePos, bCompleteReset); // Can only recalculate new average from scratch after a full reset (empty cache)
        limiter.Reset(m_writePos);
        if (bCompleteReset)
        {
          CLog::Log(LOGDEBUG,
                    "CFileCache::{} - <{}> cache completely reset for seek to position {}",
                    __FUNCTION__, m_sourcePath, plan.cachePosition);
          m_bFilling = true;
          m_writeRateLowSpeed = 0;
        }
      }

      // Completion is owned by the worker and means that the requested cache
      // position, rather than merely the physical source position, is ready.
      bool seekComplete = false;
      {
        std::lock_guard generationLock(m_generationSync);
        if (generation.IsCurrent() && m_pendingSourceSeek &&
            m_pendingSourceSeek->plan.operation.sequence == seekOperation &&
            m_writePos >= requestedPosition)
        {
          if (m_pCache->Seek(requestedPosition) == requestedPosition)
          {
            m_readPos = requestedPosition;
            m_seekCompletion = SourceSeekCompletion{generation.Value(), requestedPosition};
            m_pendingSourceSeek.reset();
            m_sourceOperationState = SourceOperationState::READY;
            seekComplete = true;
            CLog::Log(LOGDEBUG,
                      "NETN3 SEEK completion operationGeneration={} currentGeneration={} "
                      "stale=false action=accept target={} result={} source=<{}>",
                      generation.Value(), m_sourceGeneration.Current().Value(), requestedPosition,
                      requestedPosition, m_sourcePath);
            CLog::Log(LOGDEBUG,
                      "NETN8 SEEK completion generation={} operation={} requestedPosition={} "
                      "establishedPosition={} current=true classification=SUCCESS source=<{}>",
                      generation.Value(), seekOperation, requestedPosition, m_readPos.load(),
                      m_sourcePath);
          }
        }
      }
      if (seekComplete)
        m_seekEnded.Set();
    }

    std::optional<PendingSourceAlignment> pendingAlignment;
    bool waitForAlignment = false;
    {
      std::lock_guard generationLock(m_generationSync);
      if (m_pendingSourceAlignment)
      {
        if (m_pendingSourceAlignment->required && m_pendingSourceAlignment->requested)
        {
          pendingAlignment = m_pendingSourceAlignment;
          m_seekEvent.Reset();
          m_transportCancellation->Reset();
          m_source->SetTransportCancellation(m_transportCancellation);
          m_sourceOperationState = SourceOperationState::SEEKING;
        }
        else
        {
          // A retained cache can satisfy reads without moving the source. Park the
          // sole producer until a reader reaches the exact cached frontier or a new
          // seek/close wakes it.
          m_seekEvent.Reset();
          waitForAlignment = true;
        }
      }
    }

    if (waitForAlignment)
    {
      if (!m_bStop)
        m_seekEvent.Wait();
      continue;
    }

    if (pendingAlignment)
    {
      const auto generation = pendingAlignment->generation;
      const int64_t sourcePosition = pendingAlignment->sourcePosition;
      SourceOperationIdentity attemptOperation = pendingAlignment->operation;
      unsigned int sourceSeekAttempt{0};
      FileOperationResult sourceResult;
      int64_t sourceSeekResult{-1};
      FileOperationStatus sourceStatus{FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE, 0, 0};
      while (true)
      {
        sourceSeekResult = m_source->Seek(sourcePosition, SEEK_SET, attemptOperation, sourceResult);
        sourceStatus = sourceResult.operation.Matches(attemptOperation)
                           ? sourceResult.status
                           : FileOperationStatus{FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE,
                                                 0, 0};
        if (sourceSeekResult == sourcePosition ||
            sourceStatus.code != FileOperationStatusCode::RETRYABLE_TRANSPORT_FAILURE ||
            sourceSeekAttempt >= m_sourceReadRetryLimit || !generation.IsCurrent() ||
            (m_transportCancellation && m_transportCancellation->IsCancelled()))
          break;

        ++sourceSeekAttempt;
        const auto retryOperation =
            m_operationSequence.Next(generation, SourceOperationKind::RETRY,
                                     attemptOperation.sequence);
        const auto retrySeekOperation =
            m_operationSequence.Next(generation, SourceOperationKind::SEEK,
                                     retryOperation.sequence);
        CLog::Log(LOGWARNING,
                  "NETN4 RETRY generation={} operation={} parent={} kind=SEEK attempt={} "
                  "classification={} transportCode={} httpResponse={} owner=SOURCE_ALIGNMENT "
                  "decision=RETRY backoffMs=0 authority=current source=<{}>",
                  generation.Value(), retryOperation.sequence, attemptOperation.sequence,
                  sourceSeekAttempt, FileOperationStatusCodeName(sourceStatus.code),
                  sourceStatus.transportCode, sourceStatus.httpResponse, m_sourcePath);
        attemptOperation = retrySeekOperation;
      }

      if (!generation.IsCurrent())
        continue;

      std::lock_guard generationLock(m_generationSync);
      if (!generation.IsCurrent() || !m_pendingSourceAlignment ||
          m_pendingSourceAlignment->operation.sequence != pendingAlignment->operation.sequence)
        continue;

      if (sourceSeekResult != sourcePosition)
      {
        int sourceSeekError = sourceStatus.transportCode != 0 ? sourceStatus.transportCode
                                                              : GetLastError();
        if (sourceSeekError == 0)
          sourceSeekError = EIO;
        SetLastError(sourceSeekError);
        m_seekPossible = m_source->IoControl(IOControl::SEEK_POSSIBLE, nullptr);
        m_seekError = sourceSeekError;
        m_sourcePositionValid = false;
        m_pCache->EndOfInput();
        m_pendingSourceAlignment.reset();
        m_sourceOperationState = SourceOperationState::READY;
        CLog::Log(LOGERROR,
                  "CFileCache::{} - <{}> error {} aligning source to cached frontier {} "
                  "(returned {})",
                  __FUNCTION__, m_sourcePath, sourceSeekError, sourcePosition, sourceSeekResult);
        continue;
      }

      m_sourcePositionValid = true;
      m_seekError = 0;
      m_pendingSourceAlignment.reset();
      m_sourceOperationState = SourceOperationState::READY;
      CLog::Log(LOGDEBUG,
                "NETN8 ALIGNMENT completion generation={} operation={} sourcePosition={} "
                "classification=SUCCESS source=<{}>",
                generation.Value(), pendingAlignment->operation.sequence, sourcePosition,
                m_sourcePath);
      continue;
    }

    if (!m_sourcePositionValid.load())
    {
      // Cached data remains readable to clients, but the worker must never
      // continue from an uncertain physical source cursor. Only an explicit
      // seek may re-establish source authority.
      m_seekEvent.Wait(m_processWait.load());
      continue;
    }

    // variable read factor based on cache level
    if (useAdaptativeReadFactor)
    {
      // cache level [0.0 - 1.0]
      const double level = static_cast<double>(m_writePos - m_readPos) / m_maxForward;
      readFactor = static_cast<float>(level * -2.5 + 4.0); // read factor [4.0x - 1.5x]
    }

    while (m_writeRate)
    {
      if (m_writePos - m_readPos < m_writeRate * readFactor)
      {
        limiter.Reset(m_writePos);
        break;
      }

      if (limiter.Rate(m_writePos) < m_writeRate * readFactor)
        break;

      if (m_seekEvent.Wait(m_processWait.load()))
      {
        if (!m_bStop)
          m_seekEvent.Set();
        break;
      }
    }

    int64_t maxWrite;
    {
      std::lock_guard generationLock(m_generationSync);
      maxWrite = m_pCache->GetMaxWriteSize(m_chunkSize);
    }
    int64_t maxSourceRead = m_chunkSize;
    // Cap source read size by space available between current write position and EOF
    if (m_fileSize != 0)
      maxSourceRead = std::min(maxSourceRead, m_fileSize - m_writePos);

    /* Only read from source if there's enough write space in the cache
     * else we may keep disposing data and seeking back on (slow) source
     */
    if (maxWrite < maxSourceRead)
    {
      // Wait until sufficient cache write space is available
      m_pCache->m_space.Wait(5ms);
      continue;
    }

    ssize_t iRead = 0;
    CSourceGeneration::Token generation;
    {
      std::lock_guard generationLock(m_generationSync);
      if (m_sourceOperationState != SourceOperationState::READY)
        continue;
      generation = m_sourceGeneration.Current();
    }
    const auto readOperation =
        m_operationSequence.Next(generation, SourceOperationKind::READ, nextReadParent);
    nextReadParent = 0;
    FileOperationResult sourceResult;
    const bool logRead = m_n3ReadDiagnosticBudget > 0;
    if (logRead)
    {
      --m_n3ReadDiagnosticBudget;
      CLog::Log(LOGDEBUG, "NETN3 READ begin operationGeneration={} source=<{}>", generation.Value(),
                m_sourcePath);
      CLog::Log(LOGDEBUG,
                "NETN8 READ begin generation={} operation={} requestedBytes={} sourcePosition={} "
                "source=<{}>",
                generation.Value(), readOperation.sequence, maxSourceRead, m_writePos.load(), m_sourcePath);
      if (m_n3ReadDiagnosticBudget == 0)
        CLog::Log(LOGDEBUG, "NETN8 READ diagnostics exhausted source=<{}>", m_sourcePath);
    }
    if (maxSourceRead > 0)
      iRead = m_source->Read(buffer.get(), maxSourceRead, readOperation, sourceResult);
    else
      SetOperationResult(sourceResult, readOperation,
                         {FileOperationStatusCode::END_OF_INPUT, 0, 0});
    const auto sourceStatus = sourceResult.operation.Matches(readOperation)
                                  ? sourceResult.status
                                  : FileOperationStatus{FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE,
                                                         0, 0};
    std::unique_lock generationLock(m_generationSync);
    if (!generation.IsCurrent())
    {
      const auto currentGeneration = m_sourceGeneration.Current();
      CLog::Log(LOGDEBUG,
                "NETN3 READ completion operationGeneration={} currentGeneration={} "
                "stale=true action=reject source=<{}>",
                generation.Value(), currentGeneration.Value(), m_sourcePath);
      CLog::Log(LOGDEBUG,
                "NETN8 READ completion generation={} operation={} classification=STALE "
                "current=false source=<{}>",
                generation.Value(), readOperation.sequence, m_sourcePath);
      continue;
    }
    if (logRead)
    {
      CLog::Log(LOGDEBUG,
                "NETN3 READ completion operationGeneration={} currentGeneration={} "
                "stale=false action=accept result={} source=<{}>",
                generation.Value(), m_sourceGeneration.Current().Value(), iRead, m_sourcePath);
      CLog::Log(LOGDEBUG,
                "NETN8 READ completion generation={} operation={} returnedBytes={} "
                "classification={} current=true source=<{}>",
                generation.Value(), readOperation.sequence, iRead,
                FileOperationStatusCodeName(sourceStatus.code), m_sourcePath);
    }
    if (m_transportCancellation && m_transportCancellation->IsCancelled())
      CLog::Log(LOGDEBUG, "NETN2 source Read returned {} after cancellation for <{}>", iRead,
                m_sourcePath);
    if (iRead <= 0)
    {
      if (sourceStatus.code == FileOperationStatusCode::RETRYABLE_TRANSPORT_FAILURE &&
          generation.IsCurrent() &&
          (!m_transportCancellation || !m_transportCancellation->IsCancelled()))
      {
        if (m_sourceReadRetryAttempt < m_sourceReadRetryLimit)
        {
          ++m_sourceReadRetryAttempt;
          const auto retryOperation =
              m_operationSequence.Next(generation, SourceOperationKind::RETRY,
                                       readOperation.sequence);
          SourceRetryDecision decision{generation,
                                       readOperation,
                                       retryOperation,
                                       m_sourceReadRetryAttempt,
                                       sourceStatus.code,
                                       SourceRetryDecisionKind::RETRY,
                                       0,
                                       true};
          CLog::Log(LOGWARNING,
                    "NETN4 RETRY generation={} operation={} parent={} kind={} attempt={} "
                    "classification={} transportCode={} httpResponse={} owner=SOURCE_OPERATION "
                    "decision={} backoffMs={} authority={} source=<{}>",
                    decision.generation.Value(), decision.operation.sequence,
                    decision.failedOperation.sequence, "READ",
                    decision.attempt, FileOperationStatusCodeName(decision.classification),
                    sourceStatus.transportCode, sourceStatus.httpResponse,
                    SourceRetryDecisionKindName(decision.decision), decision.backoffMs,
                    decision.authorityCurrent ? "current" : "stale", m_sourcePath);
          generationLock.unlock();

          // Repositioning to the last committed cache byte is the new
          // transport-operation boundary. Check authority immediately before
          // starting it so a revoked generation cannot reconnect.
          if (generation.IsCurrent() &&
              (!m_transportCancellation || !m_transportCancellation->IsCancelled()))
          {
            const auto recoverySeekOperation =
                m_operationSequence.Next(generation, SourceOperationKind::SEEK,
                                         decision.operation.sequence);
            FileOperationResult retryResult;
            CLog::Log(LOGDEBUG,
                      "NETN8 SEEK recovery generation={} operation={} parent={} kind={} "
                      "sourcePosition={} source=<{}>",
                      generation.Value(), recoverySeekOperation.sequence,
                      recoverySeekOperation.parent,
                      SourceOperationKindName(recoverySeekOperation.kind), m_writePos.load(),
                      m_sourcePath);
            const int64_t retrySeek = m_source->Seek(m_writePos, SEEK_SET,
                                                    recoverySeekOperation, retryResult);
            if (generation.IsCurrent() &&
                retryResult.operation.Matches(recoverySeekOperation) &&
                retryResult.status.code == FileOperationStatusCode::SUCCESS &&
                retrySeek == m_writePos &&
                (!m_transportCancellation || !m_transportCancellation->IsCancelled()))
            {
              nextReadParent = decision.operation.sequence;
              continue;
            }
          }

          decision.decision = SourceRetryDecisionKind::REVOKED;
          decision.authorityCurrent = false;
          CLog::Log(LOGDEBUG,
                    "NETN4 RETRY generation={} operation={} parent={} kind=READ attempt={} "
                    "classification={} decision={} backoffMs={} authority=stale source=<{}>",
                    decision.generation.Value(), decision.operation.sequence,
                    decision.failedOperation.sequence, decision.attempt,
                    FileOperationStatusCodeName(decision.classification),
                    SourceRetryDecisionKindName(decision.decision), decision.backoffMs, m_sourcePath);
          continue;
        }

        const auto retryOperation =
            m_operationSequence.Next(generation, SourceOperationKind::RETRY,
                                     readOperation.sequence);
        const SourceRetryDecision decision{generation,
                                           readOperation,
                                           retryOperation,
                                           m_sourceReadRetryAttempt,
                                           sourceStatus.code,
                                           SourceRetryDecisionKind::TERMINAL,
                                           0,
                                           true};
        CLog::Log(LOGERROR,
                  "NETN4 RETRY generation={} operation={} parent={} kind=READ attempt={} "
                  "classification={} owner=SOURCE_OPERATION decision={} backoffMs={} "
                  "authority={} source=<{}>",
                  decision.generation.Value(), decision.operation.sequence,
                  decision.failedOperation.sequence, decision.attempt,
                  FileOperationStatusCodeName(decision.classification),
                  SourceRetryDecisionKindName(decision.decision), decision.backoffMs,
                  decision.authorityCurrent ? "current" : "stale", m_sourcePath);
      }

      generationLock.unlock();
      if (iRead < 0)
        CLog::Log(LOGERROR, "{} - <{}> source read failed with {}!", __FUNCTION__, m_sourcePath,
                  iRead);
      else if (sourceStatus.code == FileOperationStatusCode::CANCELLED)
        CLog::Log(LOGDEBUG, "CFileCache::{} - <{}> source read cancelled", __FUNCTION__,
                  m_sourcePath);
      else if (m_fileSize == 0)
        CLog::Log(LOGDEBUG,
                  "CFileCache::{} - <{}> source read didn't return any data! Hit eof(?)",
                  __FUNCTION__, m_sourcePath);
      else if (m_writePos < m_fileSize)
        CLog::Log(LOGERROR,
                  "CFileCache::{} - <{}> source read didn't return any data before eof!",
                  __FUNCTION__, m_sourcePath);
      else
        CLog::Log(LOGDEBUG, "CFileCache::{} - <{}> source read hit eof", __FUNCTION__,
                  m_sourcePath);

      {
        std::lock_guard generationLock(m_generationSync);
        if (!generation.IsCurrent())
          continue;
        m_pCache->EndOfInput();
      }

        // Keep the worker alive at EOF. EOF belongs to this source position and
        // must not terminate a seekable producer for its entire lifetime.
      while (!m_bStop)
        {
          bool seekPending{false};
          bool resumeFromSeek{false};
          bool alignmentPending{false};
          uint64_t pendingSeekGeneration{0};
          {
            std::lock_guard generationLock(m_generationSync);
            seekPending = m_pendingSourceSeek.has_value();
            if (seekPending)
            {
              pendingSeekGeneration = m_pendingSourceSeek->plan.generation.Value();
              if (m_pendingSourceSeek->sourceSeekComplete)
              {
                // The requested position could not be established before a
                // genuine EOF. Fail only this request; a later seek may still
                // establish a new source position.
                if (m_pendingSourceSeek->plan.generation.IsCurrent() &&
                    m_writePos < m_pendingSourceSeek->plan.requestedPosition)
                {
                  m_seekCompletion =
                      SourceSeekCompletion{pendingSeekGeneration, -1};
                  m_pendingSourceSeek.reset();
                  m_sourceOperationState = SourceOperationState::READY;
                  m_seekEnded.Set();
                  seekPending = false;
                }
                else
                {
                  resumeFromSeek = true;
                }
              }
              else
              {
                resumeFromSeek = true;
              }
            }
            if (resumeFromSeek && m_pendingSourceSeek &&
                m_pendingSourceSeek->plan.generation.IsCurrent())
              m_pCache->ClearEndOfInput();
            // Retained-cache activation has its own source authority. Return
            // to the producer dispatcher even when alignment is not requested
            // yet: that dispatcher parks until the retained frontier is needed.
            alignmentPending = m_pendingSourceAlignment &&
                               m_pendingSourceAlignment->generation.IsCurrent();
            if (!seekPending && !alignmentPending)
              m_seekEvent.Reset();
          }

          if (alignmentPending)
            break;

          if (resumeFromSeek)
          {
            CLog::Log(LOGDEBUG,
                      "NETN3 EOF wake currentGeneration={} pendingSeekGeneration={} "
                      "source=<{}>",
                      m_sourceGeneration.Current().Value(),
                      pendingSeekGeneration, m_sourcePath);
            m_seekEvent.Set();
            break;
          }

          if (AbortableWait(m_seekEvent) == WAIT_INTERRUPTED)
            break;
        }

      if (m_bStop)
        break; // while (!m_bStop)

      continue; // a new pending seek will be consumed at the top
    }

    m_sourceReadRetryAttempt = 0;
    int iTotalWrite = 0;
    while (!m_bStop && (iTotalWrite < iRead))
    {
      int iWrite = 0;
      iWrite = m_pCache->WriteToCache(buffer.get() + iTotalWrite, iRead - iTotalWrite);

      // write should always work. all handling of buffering and errors should be
      // done inside the cache strategy. only if unrecoverable error happened, WriteToCache would return error and we break.
      if (iWrite < 0)
      {
        CLog::Log(LOGERROR, "CFileCache::{} - <{}> error writing to cache", __FUNCTION__,
                  m_sourcePath);
        m_bStop = true;
        break;
      }
      else if (iWrite == 0)
      {
        m_pCache->m_space.Wait(5ms);
      }

      iTotalWrite += iWrite;

      // check if seek was asked. otherwise if cache is full we'll freeze.
      if (m_seekEvent.Wait(0ms))
      {
        if (!m_bStop)
          m_seekEvent.Set(); // make sure we get the seek event later.
        break;
      }
    }

    m_writePos += iTotalWrite;
    generationLock.unlock();

    // under estimate write rate by a second, to
    // avoid uncertainty at start of caching
    m_writeRateActual = average.Rate(m_writePos, 1000);

   /* NOTE: We can only reliably test for low speed condition, when the cache is *really*
    * filling. This is because as soon as it's full the average-
    * rate will become approximately the current-rate which can flag false
    * low read-rate conditions.
    */
    if (m_bFilling && m_forwardCacheSize != 0)
    {
      int64_t forward;
      {
        std::lock_guard generationLock(m_generationSync);
        forward = m_pCache->WaitForData(0, 0ms);
      }
      if (forward + m_chunkSize >= m_forwardCacheSize)
      {
        if (m_writeRateActual < m_writeRate)
          m_writeRateLowSpeed = m_writeRateActual.load();

        m_bFilling = false;
      }
    }
  }
}

void CFileCache::OnExit()
{
  m_bStop = true;
  CLog::Log(LOGDEBUG, "NETN2 cache worker exit <{}>", m_sourcePath);

  // make sure cache is set to mark end of file (read may be waiting).
  if (m_pCache)
    m_pCache->EndOfInput();

  // just in case someone's waiting...
  m_seekEnded.Set();
}

bool CFileCache::Exists(const CURL& url)
{
  return CFile::Exists(url.Get());
}

int CFileCache::Stat(const CURL& url, struct __stat64* buffer)
{
  return CFile::Stat(url.Get(), buffer);
}

ssize_t CFileCache::Read(void* lpBuf, size_t uiBufSize)
{
  std::unique_lock lock(m_sync);
  if (!m_pCache)
  {
    CLog::Log(LOGERROR, "CFileCache::{} - <{}> sanity failed. no cache strategy!", __FUNCTION__,
              m_sourcePath);
    return -1;
  }
  int64_t iRc;

  if (uiBufSize > SSIZE_MAX)
    uiBufSize = SSIZE_MAX;

retry:
  // attempt to read
  iRc = m_pCache->ReadFromCache((char *)lpBuf, uiBufSize);
  if (iRc > 0)
  {
    m_readPos += iRc;
    {
      std::lock_guard generationLock(m_generationSync);
      if (m_pendingSourceAlignment && m_pendingSourceAlignment->generation.IsCurrent() &&
          m_pendingSourceAlignment->required && !m_pendingSourceAlignment->requested &&
          m_readPos >= m_writePos)
      {
        m_pendingSourceAlignment->requested = true;
        m_seekEvent.Set();
      }
    }
    return (int)iRc;
  }

  if (iRc == CACHE_RC_WOULD_BLOCK)
  {
    if (!m_sourcePositionValid.load())
    {
      std::lock_guard generationLock(m_generationSync);
      if (m_pendingSourceAlignment && m_pendingSourceAlignment->generation.IsCurrent() &&
          m_pendingSourceAlignment->required)
      {
        m_pendingSourceAlignment->requested = true;
        m_seekEvent.Set();
      }
      else if (!m_sourcePositionValid.load())
      {
        // Alignment may have completed while this reader acquired the lock.
        SetLastError(m_seekError.load() != 0 ? m_seekError.load() : EIO);
        return -1;
      }
    }

    // just wait for some data to show up
    iRc = m_pCache->WaitForData(1, 10s);
    if (iRc > 0)
      goto retry;

    if (!m_sourcePositionValid.load())
    {
      SetLastError(m_seekError.load() != 0 ? m_seekError.load() : EIO);
      return -1;
    }
  }

  if (iRc == CACHE_RC_TIMEOUT)
  {
    CLog::Log(LOGWARNING, "CFileCache::{} - <{}> timeout waiting for data", __FUNCTION__,
              m_sourcePath);
    return -1;
  }

  if (iRc == 0)
  {
    if (m_pCache->IsEndOfInput() && m_fileSize > 0 && m_readPos >= m_fileSize)
      return 0;
    if (!m_sourcePositionValid.load())
    {
      SetLastError(m_seekError.load() != 0 ? m_seekError.load() : EIO);
      return -1;
    }
    return 0;
  }

  // unknown error code
  CLog::Log(LOGERROR, "CFileCache::{} - <{}> cache strategy returned unknown error code {}",
            __FUNCTION__, m_sourcePath, (int)iRc);
  return -1;
}

int64_t CFileCache::Seek(int64_t iFilePosition, int iWhence)
{
  std::unique_lock lock(m_sync);

  if (!m_pCache)
  {
    CLog::Log(LOGERROR, "CFileCache::{} - <{}> sanity failed. no cache strategy!", __FUNCTION__,
              m_sourcePath);
    return -1;
  }

  int64_t iCurPos = m_readPos;
  int64_t iTarget = iFilePosition;
  if (iWhence == SEEK_END)
    iTarget = m_fileSize + iTarget;
  else if (iWhence == SEEK_CUR)
    iTarget = iCurPos + iTarget;
  else if (iWhence != SEEK_SET)
    return -1;

  const bool sourcePositionInvalid = !m_sourcePositionValid.load();
  if (iTarget == m_readPos && !sourcePositionInvalid)
    return m_readPos;

  const int64_t cacheSeekResult = m_pCache->Seek(iTarget);
  if (cacheSeekResult != iTarget || sourcePositionInvalid)
  {
    if (m_seekPossible == 0)
    {
      if (m_pCache->Seek(m_readPos) != m_readPos)
        m_pCache->Reset(m_readPos);
      SetLastError(m_seekError.load() != 0 ? m_seekError.load() : EIO);
      return -1;
    }

    // HTTP range sources can satisfy a byte-accurate seek without acquiring
    // preceding tail data. Preserve the historical tag-reading preroll for
    // other transports and the existing handling of the EOF boundary itself.
    const int64_t fileSize = m_fileSize.load();
    const bool exactHttpPosition = m_exactHttpTailSeek && fileSize > 0 &&
                                   iTarget >= 0 && iTarget < fileSize;
    const int64_t seekPos = exactHttpPosition
                                ? iTarget
                                : std::min(iTarget, std::max(int64_t{0}, fileSize - m_chunkSize));

    CSourceGeneration::Token generation;
    uint64_t oldGeneration;
    uint64_t seekOperationId{0};
    SourceSeekMode seekMode{SourceSeekMode::EXACT};
    bool retainedCacheSeek{false};
    {
      std::lock_guard generationLock(m_generationSync);
      if (m_sourceOperationState == SourceOperationState::CLOSED)
        return -1;
      oldGeneration = m_sourceGeneration.Current().Value();
      const bool sourcePositionInvalidNow = !m_sourcePositionValid.load();

      // The cache strategy participates in planning, but the resulting plan is
      // published as a complete value. The worker must not recalculate this
      // physical source target after publication.
      const int64_t cacheEndPosition = m_pCache->CachedDataEndPosIfSeekTo(seekPos);
      const int64_t retainedCacheEnd = m_pCache->CachedDataEndPosIfSeekTo(iTarget);
      const SourceSeekMode retainedMode =
          (m_fileSize != 0 && retainedCacheEnd == m_fileSize) ? SourceSeekMode::CACHE_SWAP
                                                               : SourceSeekMode::CACHE_REUSE;
      const SourceSeekMode mode =
          (m_fileSize != 0 && cacheEndPosition == m_fileSize)
              ? SourceSeekMode::CACHE_SWAP
              : (cacheEndPosition > iTarget
                     ? SourceSeekMode::CACHE_REUSE
                     : (cacheEndPosition == iTarget ? SourceSeekMode::EXACT
                                                     : SourceSeekMode::BOUNDED_PREROLL));
      seekMode = mode;
      const int64_t permittedPreroll = std::max<int64_t>(0, iTarget - seekPos);
      if (mode == SourceSeekMode::BOUNDED_PREROLL &&
          (cacheEndPosition > iTarget || iTarget - cacheEndPosition > permittedPreroll))
        return -1;

      generation = m_sourceGeneration.Advance();
      const auto seekOperation = m_operationSequence.Next(generation, SourceOperationKind::SEEK);
      seekOperationId = seekOperation.sequence;

      // Generation invalidation prevents stale commit, while cancellation makes the old
      // blocking transport operation actually return. The worker resets cancellation only
      // after taking the current generation's operation under this same lock.
      const bool hasDeferredAlignment = m_pendingSourceAlignment.has_value();
      const bool reusableMode = retainedMode == SourceSeekMode::CACHE_REUSE ||
                                retainedMode == SourceSeekMode::CACHE_SWAP;
      const bool retainedCoverage = retainedCacheEnd > iTarget ||
                                    (m_fileSize > 0 && retainedCacheEnd == m_fileSize &&
                                     iTarget == m_fileSize);
      if ((m_flags & READ_MULTI_STREAM) &&
          (cacheSeekResult != iTarget || (sourcePositionInvalidNow && hasDeferredAlignment)) &&
          reusableMode && retainedCoverage && m_pCache->IsCachedPosition(iTarget) &&
          (!sourcePositionInvalidNow || hasDeferredAlignment) && CThread::IsRunning() &&
          m_pCache->ActivateCachedPosition(iTarget))
      {
        m_pendingSourceSeek.reset();
        m_pendingSourceAlignment.reset();
        m_seekCompletion.reset();
        m_readPos = iTarget;
        m_writePos = m_pCache->CachedDataEndPos();
        if (m_writePos != retainedCacheEnd)
        {
          CLog::Log(LOGERROR,
                    "CFileCache::{} - <{}> retained cache frontier changed during activation: "
                    "planned={} actual={}",
                    __FUNCTION__, m_sourcePath, retainedCacheEnd, m_writePos.load());
          m_sourceOperationState = SourceOperationState::READY;
          return -1;
        }

        const bool reachedKnownEof = m_fileSize > 0 && m_writePos == m_fileSize;
        if (reachedKnownEof)
          m_pCache->EndOfInput();
        else
          m_pCache->ClearEndOfInput();

        const bool alignmentRequired = retainedMode != SourceSeekMode::CACHE_SWAP;
        const auto alignmentOperation =
            m_operationSequence.Next(generation, SourceOperationKind::SEEK,
                                     seekOperation.sequence);
        m_pendingSourceAlignment = PendingSourceAlignment{
            generation, alignmentOperation, m_writePos, alignmentRequired, false};
        m_sourcePositionValid = false;
        m_seekError = 0;
        m_sourceOperationState = SourceOperationState::ALIGNMENT_PENDING;
        RequestCancel();
        retainedCacheSeek = true;
        CLog::Log(LOGDEBUG,
                  "NETN8 CACHE_REUSE publish generation={} operation={} alignmentOperation={} "
                  "requestedPosition={} retainedFrontier={} alignmentRequired={} "
                  "source=<{}>",
                  generation.Value(), seekOperation.sequence, alignmentOperation.sequence,
                  iTarget, m_writePos.load(), alignmentRequired, m_sourcePath);
      }
      else
      {
        m_pendingSourceAlignment.reset();
        m_pendingSourceSeek = PendingSourceSeek{
            SourceSeekPlan{generation, seekOperation, iTarget, cacheEndPosition, seekPos,
                           cacheEndPosition, permittedPreroll, mode,
                           sourcePositionInvalidNow || mode != SourceSeekMode::CACHE_SWAP},
            false};
        m_seekCompletion.reset();
        m_seekEnded.Reset();
        RequestCancel();
      }

      CLog::Log(LOGDEBUG,
                "NETN8 SEEK plan generation={} operation={} requestedPosition={} "
                "physicalSourcePosition={} cachePosition={} cacheEndPosition={} mode={} "
                "boundedPreroll={} permittedPreroll={} source=<{}>",
                generation.Value(), seekOperation.sequence, iTarget, cacheEndPosition, seekPos,
                cacheEndPosition, SourceSeekModeName(mode), iTarget - cacheEndPosition,
                permittedPreroll, m_sourcePath);
    }
    CLog::Log(LOGDEBUG, "NETN3 SEEK advance old={} new={} target={} source=<{}>", oldGeneration,
              generation.Value(), iTarget, m_sourcePath);
    CLog::Log(LOGDEBUG,
              "NETN8 SEEK request generation={} operation={} requestedPosition={} "
              "mode={} source=<{}>",
              generation.Value(), seekOperationId, iTarget, SourceSeekModeName(seekMode), m_sourcePath);

    m_seekEvent.Set();
    if (retainedCacheSeek)
      return iTarget;

    while (true)
    {
      if (m_seekEnded.Wait(100ms))
      {
        std::lock_guard generationLock(m_generationSync);
        if (!generation.IsCurrent())
          return -1;
        if (m_seekCompletion && m_seekCompletion->generation == generation.Value())
          break;
      }

      // SeekEnded will never be set if FileCache thread is not running
      if (!CThread::IsRunning())
        return -1;
    }

    int64_t seekResult;
    {
      std::lock_guard generationLock(m_generationSync);
      if (!generation.IsCurrent() || !m_seekCompletion ||
          m_seekCompletion->generation != generation.Value())
        return -1;
      seekResult = m_seekCompletion->result;
    }
    if (seekResult != iTarget)
    {
      SetLastError(m_seekError.load() != 0 ? m_seekError.load() : EIO);
      return -1;
    }

    m_readPos = iTarget;
    m_seekEvent.Reset();
  }
  else
  {
    m_readPos = iTarget;
    m_seekError = 0;
  }

  return iTarget;
}

void CFileCache::Close()
{
  CLog::Log(LOGDEBUG, "NETN2 CFileCache Close begin <{}>", m_sourcePath);

  uint64_t revokedGeneration;
  {
    std::lock_guard lock(m_generationSync);
    revokedGeneration = m_sourceGeneration.Current().Value();
    m_sourceOperationState = SourceOperationState::CLOSED;
    m_pendingSourceSeek.reset();
    m_pendingSourceAlignment.reset();
    m_seekCompletion.reset();
    m_sourceGeneration.Revoke();
  }
  CLog::Log(LOGDEBUG, "NETN3 CLOSE revoke generation={} source=<{}>", revokedGeneration,
            m_sourcePath);
  CLog::Log(LOGDEBUG, "NETN8 CLOSE revokeGeneration={} operation={} source=<{}>",
            revokedGeneration, m_operationSequence.Next(m_sourceGeneration.FromValue(revokedGeneration),
                                                        SourceOperationKind::CLOSE)
                                  .sequence,
            m_sourcePath);
  RequestCancel();
  CLog::Log(LOGDEBUG, "NETN2 transport cancellation requested <{}>", m_sourcePath);

  CLog::Log(LOGDEBUG, "NETN2 StopThread begin <{}>", m_sourcePath);
  StopThread();
  CLog::Log(LOGDEBUG, "NETN2 join returned <{}>", m_sourcePath);

  std::unique_lock lock(m_sync);
  if (m_pCache)
    m_pCache->Close();

  CLog::Log(LOGDEBUG, "NETN2 source Close begin <{}>", m_sourcePath);
  m_source->Close();
  m_sourcePositionValid = false;
  CLog::Log(LOGDEBUG, "NETN2 source Close end <{}>", m_sourcePath);
  CLog::Log(LOGDEBUG, "NETN2 CFileCache Close end <{}>", m_sourcePath);
}

int64_t CFileCache::GetPosition()
{
  return m_readPos;
}

int64_t CFileCache::GetLength()
{
  return m_fileSize;
}

void CFileCache::StopThread(bool bWait /*= true*/)
{
  m_bStop = true;
  //Process could be waiting for seekEvent
  m_seekEvent.Set();
  CThread::StopThread(bWait);
}

const std::string CFileCache::GetProperty(XFILE::FileProperty type, const std::string &name) const
{
  if (!m_source->GetImplementation())
    return IFile::GetProperty(type, name);

  return m_source->GetImplementation()->GetProperty(type, name);
}

int CFileCache::IoControl(IOControl request, void* param)
{
  if (request == IOControl::CACHE_STATUS)
  {
    SCacheStatus* status = (SCacheStatus*)param;
    status->maxforward = m_maxForward;
    {
      std::lock_guard generationLock(m_generationSync);
      status->forward = m_pCache->WaitForData(0, 0ms);
    }
    status->maxrate = m_writeRate;
    status->currate = m_writeRateActual;
    status->lowrate = m_writeRateLowSpeed.exchange(0); // Consume low speed condition
    return 0;
  }

  if (request == IOControl::CACHE_SETRATE)
  {
    m_writeRate = *static_cast<uint32_t*>(param);

    const double mBits = m_writeRate / 1024.0 / 1024.0 * 8.0; // Mbit/s

    // calculates wait time inversely proportional to the bitrate
    // and limited between 30 - 100 ms
    const int wait = std::clamp(static_cast<int>(110.0 - mBits), 30, 100);

    m_processWait = std::chrono::milliseconds(wait);

    CLog::Log(LOGDEBUG,
              "CFileCache::IoControl - setting maxRate to {:.2f} Mbit/s with processWait of {} ms",
              mBits, wait);
    return 0;
  }

  if (request == IOControl::SEEK_POSSIBLE)
    return m_seekPossible;

  return -1;
}
