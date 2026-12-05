/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DirectoryCache.h"
#include "IDirectory.h"
#include "MediaSource.h"
#include "URL.h"
#include "threads/IRunnable.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>

namespace XFILE
{

  /*!
  \ingroup windows
  \brief Get access to shares and it's directories.
  */
  class CVirtualDirectory : public IDirectory
  {
  public:
    CVirtualDirectory(void);
    ~CVirtualDirectory(void) override;
    bool GetDirectory(const CURL& url, CFileItemList &items) override;
    void CancelDirectory() override;
    bool GetDirectory(const CURL& url,
                      CFileItemList& items,
                      bool bUseFileDirectories,
                      bool keepImpl,
                      CDirectoryCache::PendingWrite* cacheWrite = nullptr);
    void SetSources(const std::vector<CMediaSource>& sources);
    inline unsigned int GetNumberOfSources() { return static_cast<uint32_t>(m_sources.size()); }

    bool IsSource(const std::string& strPath,
                  std::vector<CMediaSource>* sources = NULL,
                  std::string* name = NULL) const;
    bool IsInSource(const std::string& strPath) const;

    inline const CMediaSource& operator[](const int index) const { return m_sources[index]; }

    inline CMediaSource& operator[](const int index) { return m_sources[index]; }

    void GetSources(std::vector<CMediaSource>& sources) const;

    void AllowNonLocalSources(bool allow) { m_allowNonLocalSources = allow; }

    // Capture configuration on the caller before starting a directory worker.
    // Backend instances and pending interactive requirements belong to one request.
    std::unique_ptr<CVirtualDirectory> CreateRequest(bool backgroundRefresh = false) const;

    std::shared_ptr<IDirectory> GetDirImpl() const { return m_pDir.load(); }
    void ReleaseDirImpl() { m_pDir.store(nullptr); }
    bool IsCancelled() const;

  protected:
    void CacheThumbs(CFileItemList &items);

    std::vector<CMediaSource> m_sources;
    bool m_allowNonLocalSources;
    // The waiting caller can cancel while the worker publishes or retires its backend.
    // A cancellation takes a local strong reference before invoking the backend.
    std::atomic<std::shared_ptr<IDirectory>> m_pDir;
    mutable std::mutex m_cancelMutex;
    bool m_cancelRequested{false};

    bool PublishDirImpl(const std::shared_ptr<IDirectory>& directory);
  };

  class CGetDirectoryItems final : public IRunnable
  {
  public:
    CGetDirectoryItems(const CVirtualDirectory& dir,
                       const CURL& url,
                       bool useDir,
                       bool keepImpl,
                       bool deferCache = false);
    // Transfer a configuration snapshot owned exclusively by this request.
    CGetDirectoryItems(std::unique_ptr<CVirtualDirectory> request,
                       const CURL& url,
                       bool useDir,
                       bool keepImpl,
                       bool deferCache = false);
    ~CGetDirectoryItems() override;

    void Run() override;
    void Cancel() override;
    bool WasCancelled() const;

    // Cancellation and result transfer are mutually exclusive. The owner must
    // still join all execution/cancellation calls before destroying the request.
    bool GetResult() const;
    // Interactive requirements belong only to an unsuccessful completed attempt.
    std::shared_ptr<IDirectory> GetDirImpl() const;
    [[nodiscard]] std::unique_ptr<CFileItemList> TakeResult(
        std::unique_ptr<CDirectoryCache::PendingWrite>* cacheWrite = nullptr);

  private:
    enum class State
    {
      READY,
      RUNNING,
      FAILED,
      SUCCEEDED,
      TAKEN,
      CANCELLED,
    };
    const std::unique_ptr<CVirtualDirectory> m_dir;
    const CURL m_url;
    std::unique_ptr<CFileItemList> m_items;
    std::unique_ptr<CDirectoryCache::PendingWrite> m_cacheWrite;
    const bool m_useDir;
    const bool m_keepImpl;
    mutable std::mutex m_stateMutex;
    State m_state{State::READY};
  };
}
