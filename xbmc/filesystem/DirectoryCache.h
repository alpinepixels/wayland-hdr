/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "IDirectory.h"
#include "threads/CriticalSection.h"

#include <functional>
#include <memory>
#include <set>
#include <unordered_map>

class CURL;

namespace XFILE
{
  class CDirectoryCache
  {
    class CDir
    {
    public:
      explicit CDir(CacheType cacheType);
      CDir(CDir&& dir) = default;
      CDir& operator=(CDir&& dir) = default;
      virtual ~CDir();

      void SetLastAccess(unsigned int &accessCounter);
      unsigned int GetLastAccess() const { return m_lastAccess; }

      std::unique_ptr<CFileItemList> m_Items;
      CacheType m_cacheType;

    private:
      CDir(const CDir&) = delete;
      CDir& operator=(const CDir&) = delete;
      unsigned int m_lastAccess;
    };
    // Identity of one path generation, shared only by its pending writes.
    struct WriteAuthority
    {
    };

  public:
    // A request-private raw directory cache update. Preparing or discarding it
    // never changes shared cache contents. Only the accepting owner publishes it.
    class PendingWrite
    {
    public:
      PendingWrite() = default;
      PendingWrite(const PendingWrite&) = delete;
      PendingWrite& operator=(const PendingWrite&) = delete;

    private:
      friend class CDirectoryCache;
      std::string m_key;
      const CDirectoryCache* m_owner{nullptr};
      std::shared_ptr<const WriteAuthority> m_authority;
      bool m_ready{false};
      std::unique_ptr<CDir> m_directory;
    };

    void BeginWrite(const CURL& url, PendingWrite& write);
    void PrepareWrite(PendingWrite& write, const CFileItemList& items, CacheType cacheType);
    // Consumes the candidate even if intervening cache mutation makes it obsolete.
    bool PublishWrite(PendingWrite& write);

    CDirectoryCache(void);
    virtual ~CDirectoryCache(void);
    bool GetDirectory(const CURL& url, CFileItemList& items, bool retrieveAll = false);
    void SetDirectory(const CURL& url, const CFileItemList& items, CacheType cacheType);
    void ClearDirectory(const CURL& url);
    void ClearFile(const CURL& url);
    void ClearSubPaths(const CURL& url);
    void Clear();
    void AddFile(const CURL& url);
    bool FileExists(const CURL& url, bool& foundInCache);
#ifdef _DEBUG
    void PrintStats() const;
#endif
  private:
    void InitCache(const std::set<std::string>& dirs);
    void ClearCache(std::set<std::string>& dirs);
    void CheckIfFull();

    struct StringHash
    {
      using is_transparent = void; // Enables heterogeneous operations.
      std::size_t operator()(std::string_view sv) const
      {
        std::hash<std::string_view> hasher;
        return hasher(sv);
      }
    };
    using DirCache = std::unordered_map<std::string, CDir, StringHash, std::equal_to<>>;
    DirCache m_cache;

    mutable CCriticalSection m_cs;

    unsigned int m_accessCounter;
    // Weak entries never keep a retired request alive. Expired entries are
    // removed on admission, so storage is bounded by pending work rather than
    // the history of paths visited. All registry operations use m_cs.
    std::unordered_map<std::string, std::weak_ptr<const WriteAuthority>, StringHash,
                       std::equal_to<>>
        m_pendingWrites;

#ifdef _DEBUG
    unsigned int m_cacheHits;
    unsigned int m_cacheMisses;
#endif
  };
}
extern XFILE::CDirectoryCache g_directoryCache;
