/*
 *  Copyright (C) 2011-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

// FileNFS.cpp: implementation of the CNFSFile class.
//
//////////////////////////////////////////////////////////////////////

#include "NFSFile.h"

#include "ServiceBroker.h"
#include "network/DNSNameCache.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "filesystem/TransportCancellation.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <inttypes.h>
#include <cerrno>
#include <cstring>
#include <mutex>

#if !defined(TARGET_WINDOWS)
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#endif

#include <nfsc/libnfs.h>
#include <nfsc/libnfs-raw.h>
#include <nfsc/libnfs-raw-mount.h>

#ifdef TARGET_WINDOWS
#include <fcntl.h>
#include <sys\stat.h>
#ifndef S_ISDIR
#define S_ISDIR(m) (((m) & _S_IFDIR) != 0)
#endif
#endif

#if defined(TARGET_WINDOWS)
#define S_IRGRP 0
#define S_IROTH 0
#define S_IWUSR _S_IWRITE
#define S_IRUSR _S_IREAD
#endif

using namespace XFILE;

using namespace std::chrono_literals;

namespace
{
// Default "lease_time" on most Linux NFSv4 servers are 90s.
// See: https://linux-nfs.org/wiki/index.php/NFS_lock_recovery_notes
// Keep alive interval should be always less than lease_time to avoid client session expires

constexpr auto CONTEXT_TIMEOUT = 60s; // 2/3 parts of lease_time
constexpr auto KEEP_ALIVE_TIMEOUT = 45s; // half of lease_time
constexpr auto IDLE_TIMEOUT = 30s; // close fast unused contexts when no active connections

constexpr int NFS4ERR_EXPIRED = -11; // client session expired due idle time greater than lease_time

constexpr auto SETTING_NFS_VERSION = "nfs.version";
constexpr auto SETTING_NFS_CHUNKSIZE = "nfs.chunksize";
} // unnamed namespace

CNfsConnection::CNfsConnection()
  : m_pNfsContext(NULL),
    m_exportPath(""),
    m_hostName(""),
    m_resolvedHostName(""),
    m_IdleTimeout(std::chrono::steady_clock::now() + IDLE_TIMEOUT)
{
}

CNfsConnection::~CNfsConnection()
{
  Deinit();
}

void CNfsConnection::resolveHost(const CURL& url)
{
  // resolve if hostname has changed
  CServiceBroker::GetDNSNameCache()->Lookup(url.GetHostName(), m_resolvedHostName);
}

std::list<std::string> CNfsConnection::GetExportList(const CURL& url)
{
  std::list<std::string> retList;

  struct exportnode *exportlist, *tmp;
#ifdef HAS_NFS_MOUNT_GETEXPORTS_TIMEOUT
  exportlist = mount_getexports_timeout(
      m_resolvedHostName.c_str(),
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_nfsTimeout * 1000);
#else
  exportlist = mount_getexports(m_resolvedHostName.c_str());
#endif

  for (tmp = exportlist; tmp != NULL; tmp = tmp->ex_next)
  {
    std::string exportStr = std::string(tmp->ex_dir);

    retList.push_back(exportStr);
  }

  mount_free_export_list(exportlist);
  retList.sort();
  retList.reverse();

  return retList;
}

void CNfsConnection::clearMembers()
{
    // NOTE - DON'T CLEAR m_exportList HERE!
    // splitUrlIntoExportAndPath checks for m_exportList.empty()
    // and would query the server in an excessive unwanted fashion
    // also don't clear m_KeepAliveTimeouts here because we
    // would loose any "paused" file handles during export change
    m_exportPath.clear();
    m_hostName.clear();
    m_writeChunkSize = 0;
    m_readChunkSize = 0;
    m_pNfsContext = NULL;
}

void CNfsConnection::destroyOpenContexts()
{
  std::unique_lock lock(openContextLock);
  for (auto& it : m_openContextMap)
  {
    nfs_destroy_context(it.second.pContext);
  }
  m_openContextMap.clear();
}

void CNfsConnection::destroyContext(const std::string &exportName)
{
  std::unique_lock lock(openContextLock);
  tOpenContextMap::iterator it = m_openContextMap.find(exportName.c_str());
  if (it != m_openContextMap.end())
  {
    nfs_destroy_context(it->second.pContext);
    m_openContextMap.erase(it);
  }
}

struct nfs_context *CNfsConnection::getContextFromMap(const std::string &exportname, bool forceCacheHit/* = false*/)
{
  struct nfs_context *pRet = NULL;
  std::unique_lock lock(openContextLock);

  tOpenContextMap::iterator it = m_openContextMap.find(exportname.c_str());
  if (it != m_openContextMap.end())
  {
    //check if context has timed out already
    auto now = std::chrono::steady_clock::now();
    auto duration =
        std::chrono::duration_cast<std::chrono::milliseconds>(now - it->second.lastAccessedTime);
    if (duration < CONTEXT_TIMEOUT || forceCacheHit)
    {
      //its not timedout yet or caller wants the cached entry regardless of timeout
      //refresh access time of that
      //context and return it
      if (!forceCacheHit) // only log it if this isn't the resetkeepalive on each read ;)
        CLog::Log(LOGDEBUG, "NFS: Refreshing context for {}, old: {}, new: {}", exportname,
                  it->second.lastAccessedTime.time_since_epoch().count(),
                  now.time_since_epoch().count());
      it->second.lastAccessedTime = now;
      pRet = it->second.pContext;
    }
    else
    {
      //context is timed out
      //destroy it and return NULL
      CLog::Log(LOGDEBUG, "NFS: Old context timed out - destroying it");
      nfs_destroy_context(it->second.pContext);
      m_openContextMap.erase(it);
    }
  }
  return pRet;
}

CNfsConnection::ContextStatus CNfsConnection::getContextForExport(const std::string& exportname)
{
  CNfsConnection::ContextStatus ret = CNfsConnection::ContextStatus::INVALID;

  clearMembers();

  m_pNfsContext = getContextFromMap(exportname);

  if(!m_pNfsContext)
  {
    CLog::Log(LOGDEBUG, "NFS: Context for {} not open - get a new context.", exportname);
    m_pNfsContext = nfs_init_context();

    if(!m_pNfsContext)
    {
      CLog::Log(LOGERROR,"NFS: Error initcontext in getContextForExport.");
    }
    else
    {
      struct contextTimeout tmp;
      std::unique_lock lock(openContextLock);
      setOptions(m_pNfsContext);
      tmp.pContext = m_pNfsContext;
      tmp.lastAccessedTime = std::chrono::steady_clock::now();
      m_openContextMap[exportname] = tmp; //add context to list of all contexts
      ret = CNfsConnection::ContextStatus::NEW;
    }
  }
  else
  {
    ret = CNfsConnection::ContextStatus::CACHED;
    CLog::Log(LOGDEBUG,"NFS: Using cached context.");
  }
  m_lastAccessedTime = std::chrono::steady_clock::now();

  return ret;
}

bool CNfsConnection::splitUrlIntoExportAndPath(const CURL& url, std::string &exportPath, std::string &relativePath)
{
  //refresh exportlist if empty or hostname change
  if(m_exportList.empty() || !StringUtils::EqualsNoCase(url.GetHostName(), m_hostName))
  {
    const auto settingsComponent = CServiceBroker::GetSettingsComponent();
    if (!settingsComponent)
      return false;

    const auto settings = settingsComponent->GetSettings();
    if (!settings)
      return false;

    const int nfsVersion = settings->GetInt(SETTING_NFS_VERSION);

    if (nfsVersion == 4)
      m_exportList = {"/"};
    else
      m_exportList = GetExportList(url);
  }

  return splitUrlIntoExportAndPath(url, exportPath, relativePath, m_exportList);
}

bool CNfsConnection::splitUrlIntoExportAndPath(const CURL& url,std::string &exportPath, std::string &relativePath, std::list<std::string> &exportList)
{
    bool ret = false;

    if(!exportList.empty())
    {
      relativePath = "";
      exportPath = "";

      std::string path = url.GetFileName();

      //GetFileName returns path without leading "/"
      //but we need it because the export paths start with "/"
      //and path.Find(*it) wouldn't work else
      if(path[0] != '/')
      {
        path = "/" + path;
      }

      for (const std::string& it : exportList)
      {
        //if path starts with the current export path
        if (URIUtils::PathHasParent(path, it))
        {
          /* It's possible that PathHasParent() may not find the correct match first/
           * As an example, if /path/ & and /path/sub/ are exported, but
           * the user specifies the path /path/subdir/ (from /path/ export).
           * If the path is longer than the exportpath, make sure / is next.
           */
          if ((path.length() > it.length()) && (path[it.length()] != '/') && it != "/")
            continue;
          exportPath = it;
          //handle special case where root is exported
          //in that case we don't want to strip off to
          //much from the path
          if( exportPath == path )
            relativePath = "//";
          else if( exportPath == "/" )
            relativePath = "//" + path.substr(exportPath.length());
          else
            relativePath = "//" + path.substr(exportPath.length()+1);
          ret = true;
          break;
        }
      }
    }
    return ret;
}

bool CNfsConnection::Connect(const CURL& url, std::string &relativePath)
{
  std::unique_lock lock(*this);
  int nfsRet = 0;
  std::string exportPath;

  resolveHost(url);
  bool ret = splitUrlIntoExportAndPath(url, exportPath, relativePath);

  auto now = std::chrono::steady_clock::now();
  auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(now - m_lastAccessedTime);

  if ((ret && (exportPath != m_exportPath || url.GetHostName() != m_hostName)) ||
      duration > CONTEXT_TIMEOUT)
  {
    CNfsConnection::ContextStatus contextRet = getContextForExport(url.GetHostName() + exportPath);

    // we need a new context because sharename or hostname has changed
    if (contextRet == CNfsConnection::ContextStatus::INVALID)
    {
      return false;
    }

    // new context was created - we need to mount it
    if (contextRet == CNfsConnection::ContextStatus::NEW)
    {
      //we connect to the directory of the path. This will be the "root" path of this connection then.
      //So all fileoperations are relative to this mountpoint...
      nfsRet = nfs_mount(m_pNfsContext, m_resolvedHostName.c_str(), exportPath.c_str());

      if(nfsRet != 0)
      {
        CLog::Log(LOGERROR, "NFS: Failed to mount nfs share: {} ({})", exportPath,
                  nfs_get_error(m_pNfsContext));
        destroyContext(url.GetHostName() + exportPath);
        return false;
      }
      CLog::Log(LOGDEBUG, "NFS: Connected to server {} and export {}", url.GetHostName(),
                exportPath);
    }
    m_exportPath = exportPath;
    m_hostName = url.GetHostName();

    // read chunksize only works after mount
    m_readChunkSize = nfs_get_readmax(m_pNfsContext);
    m_writeChunkSize = nfs_get_writemax(m_pNfsContext);

    const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    const uint64_t chunkSize =
        settings ? (settings->GetInt(SETTING_NFS_CHUNKSIZE) * 1024) : (128 * 1024);

    if (m_readChunkSize == 0)
    {
      CLog::Log(LOGDEBUG, "NFS Server did not return max read chunksize - Using setting value {}",
                chunkSize);
      m_readChunkSize = chunkSize;
    }
    else if (chunkSize < m_readChunkSize)
    {
      CLog::Log(LOGDEBUG,
                "NFS Server max read chunksize ({}) is bigger than client setting - Using client "
                "value {}",
                m_readChunkSize, chunkSize);
      m_readChunkSize = chunkSize;
    }

    if (m_writeChunkSize == 0)
    {
      CLog::Log(LOGDEBUG, "NFS Server did not return max write chunksize - Using setting value {}",
                chunkSize);
      m_writeChunkSize = chunkSize;
    }
    else if (chunkSize < m_writeChunkSize)
    {
      CLog::Log(LOGDEBUG,
                "NFS Server max write chunksize ({}) is bigger than client setting - Using client "
                "value {}",
                m_writeChunkSize, chunkSize);
      m_writeChunkSize = chunkSize;
    }

    if (contextRet == CNfsConnection::ContextStatus::NEW)
    {
      CLog::Log(LOGDEBUG, "NFS: chunks: r/w {}/{}", (int)m_readChunkSize, (int)m_writeChunkSize);
    }
  }
  return ret;
}

bool CNfsConnection::PreparePrivateConnection(const CURL& url,
                                               std::string& exportPath,
                                               std::string& relativePath,
                                               std::string& server)
{
  std::unique_lock lock(*this);
  resolveHost(url);
  if (!splitUrlIntoExportAndPath(url, exportPath, relativePath))
    return false;

  server = m_resolvedHostName;
  return true;
}

void CNfsConnection::Deinit()
{
  if(m_pNfsContext)
  {
    destroyOpenContexts();
    m_pNfsContext = NULL;
  }
  clearMembers();
  // clear any keep alive timeouts on deinit
  m_KeepAliveTimeouts.clear();
}

/* This is called from CApplication::ProcessSlow() and is used to tell if nfs have been idle for too long */
void CNfsConnection::CheckIfIdle()
{
  /* We check if there are open connections. This is done without a lock to not halt the mainthread. It should be thread safe as
   worst case scenario is that m_OpenConnections could read 0 and then changed to 1 if this happens it will enter the if which will lead to another check, which is locked.  */
  if (m_OpenConnections == 0 && m_pNfsContext != NULL)
  { /* I've set the the maximum IDLE time to be 1 min and 30 sec. */
    std::unique_lock lock(*this);
    if (m_OpenConnections == 0 /* check again - when locked */)
    {
      const auto now = std::chrono::steady_clock::now();

      if (m_IdleTimeout < now)
      {
        CLog::Log(LOGINFO, "NFS is idle. Closing the remaining connections.");
        gNfsConnection.Deinit();
      }
    }
  }

  if( m_pNfsContext != NULL )
  {
    std::unique_lock lock(keepAliveLock);

    const auto now = std::chrono::steady_clock::now();

    //handle keep alive on opened files
    for (auto& it : m_KeepAliveTimeouts)
    {
      if (it.second.refreshTime < now)
      {
        keepAlive(it.second.pContext, it.first);
        //reset timeout
        resetKeepAlive(it.second.exportPath, it.second.pContext, it.first);
      }
    }
  }
}

//remove file handle from keep alive list on file close
void CNfsConnection::removeFromKeepAliveList(struct nfsfh  *_pFileHandle)
{
  std::unique_lock lock(keepAliveLock);
  m_KeepAliveTimeouts.erase(_pFileHandle);
}

//reset timeouts on read
void CNfsConnection::resetKeepAlive(const std::string& _exportPath,
                                     struct nfs_context* _pContext,
                                     struct nfsfh* _pFileHandle)
{
  std::unique_lock lock(keepAliveLock);

  // if we keep alive using m_pNfsContext we need to mark
  // its last access time too here
  if (m_pNfsContext == _pContext)
  {
    m_lastAccessedTime = std::chrono::steady_clock::now();
  }

  //adds new keys - refreshes existing ones
  m_KeepAliveTimeouts[_pFileHandle].pContext = _pContext;
  m_KeepAliveTimeouts[_pFileHandle].exportPath = _exportPath;
  m_KeepAliveTimeouts[_pFileHandle].refreshTime = m_lastAccessedTime + KEEP_ALIVE_TIMEOUT;
}

//keep alive the filehandles nfs connection
//by blindly doing a read 32bytes - seek back to where
//we were before
void CNfsConnection::keepAlive(struct nfs_context* _pContext, struct nfsfh* _pFileHandle)
{
  uint64_t offset = 0;
  char buffer[32];
  // this also refreshes the last accessed time for the context
  // true forces a cachehit regardless the context is timedout
  // on this call we are sure its not timedout even if the last accessed
  // time suggests it.
  CLog::LogF(LOGDEBUG, "sending keep alive after {}s.",
             std::chrono::duration_cast<std::chrono::seconds>(KEEP_ALIVE_TIMEOUT).count());

  std::unique_lock lock(*this);

  nfs_lseek(_pContext, _pFileHandle, 0, SEEK_CUR, &offset);

#ifdef LIBNFS_API_V2
  int bytes = nfs_read(_pContext, _pFileHandle, buffer, sizeof(buffer));
#else
  int bytes = nfs_read(_pContext, _pFileHandle, sizeof(buffer), buffer);
#endif
  if (bytes < 0)
  {
    CLog::LogF(LOGERROR, "nfs_read - Error ({}, {})", bytes, nfs_get_error(_pContext));
    return;
  }

  nfs_lseek(_pContext, _pFileHandle, offset, SEEK_SET, &offset);
}

int CNfsConnection::stat(const CURL& url, nfs_stat_64* statbuff)
{
  std::unique_lock lock(*this);
  int nfsRet = 0;
  std::string exportPath;
  std::string relativePath;
  struct nfs_context *pTmpContext = NULL;

  resolveHost(url);

  if(splitUrlIntoExportAndPath(url, exportPath, relativePath))
  {
    pTmpContext = nfs_init_context();

    if(pTmpContext)
    {
      setOptions(pTmpContext);
      //we connect to the directory of the path. This will be the "root" path of this connection then.
      //So all fileoperations are relative to this mountpoint...
      nfsRet = nfs_mount(pTmpContext, m_resolvedHostName.c_str(), exportPath.c_str());

      if(nfsRet == 0)
      {
        nfsRet = nfs_stat64(pTmpContext, relativePath.c_str(), statbuff);
      }
      else
      {
        CLog::Log(LOGERROR, "NFS: Failed to mount nfs share: {} ({})", exportPath,
                  nfs_get_error(m_pNfsContext));
      }

      nfs_destroy_context(pTmpContext);
      CLog::Log(LOGDEBUG, "NFS: Connected to server {} and export {} in tmpContext",
                url.GetHostName(), exportPath);
    }
  }
  return nfsRet;
}

/* The following two function is used to keep track on how many Opened files/directories there are.
needed for unloading the dylib*/
void CNfsConnection::AddActiveConnection()
{
  std::unique_lock lock(*this);
  m_OpenConnections++;
}

void CNfsConnection::AddIdleConnection()
{
  std::unique_lock lock(*this);
  m_OpenConnections--;
  /* If we close a file we reset the idle timer so that we don't have any weird behaviours if a user
   leaves the movie paused for a long while and then press stop */
  const auto now = std::chrono::steady_clock::now();
  m_IdleTimeout = now + IDLE_TIMEOUT;
}


void CNfsConnection::setOptions(struct nfs_context* context)
{
  const auto settingsComponent = CServiceBroker::GetSettingsComponent();
  if (!settingsComponent)
    return;

  const auto advancedSettings = settingsComponent->GetAdvancedSettings();
  if (!advancedSettings)
    return;

  uint32_t timeout = advancedSettings->m_nfsTimeout;
  nfs_set_timeout(context, timeout > 0 ? timeout * 1000 : -1);

  int retries = advancedSettings->m_nfsRetries;
  nfs_set_autoreconnect(context, retries);

  const auto settings = settingsComponent->GetSettings();
  if (!settings)
    return;

  const int nfsVersion = settings->GetInt(SETTING_NFS_VERSION);

  int ret = nfs_set_version(context, nfsVersion);
  if (ret != 0)
  {
    CLog::Log(LOGERROR, "NFS: Failed to set nfs version: {} ({})", nfsVersion,
              nfs_get_error(context));
    return;
  }

  CLog::Log(LOGDEBUG, "NFS: version: {}", nfsVersion);
}

CNfsConnection gNfsConnection;

CNFSFile::CNFSFile()
: m_pFileHandle(NULL)
, m_pNfsContext(NULL)
, m_transportCancellation(std::make_shared<CTransportCancellation>())
{
#if !defined(TARGET_WINDOWS)
  if (pipe(m_wakePipe) == 0)
  {
    const int flags = fcntl(m_wakePipe[1], F_GETFL, 0);
    fcntl(m_wakePipe[1], F_SETFL, flags | O_NONBLOCK);
  }
#endif
  gNfsConnection.AddActiveConnection();
}

CNFSFile::~CNFSFile()
{
  Close();
#if !defined(TARGET_WINDOWS)
  if (m_wakePipe[0] >= 0)
    close(m_wakePipe[0]);
  if (m_wakePipe[1] >= 0)
    close(m_wakePipe[1]);
#endif
  gNfsConnection.AddIdleConnection();
}

int64_t CNFSFile::GetPosition()
{
#if !defined(TARGET_WINDOWS)
  if (m_privateContext)
    return static_cast<int64_t>(m_nextReadOffset);
#endif

  int ret = 0;
  uint64_t offset = 0;
  std::unique_lock lock(gNfsConnection);

  if (gNfsConnection.GetNfsContext() == NULL || m_pFileHandle == NULL) return 0;

  ret = nfs_lseek(gNfsConnection.GetNfsContext(), m_pFileHandle, 0, SEEK_CUR, &offset);

  if (ret < 0)
  {
    CLog::Log(LOGERROR, "NFS: Failed to lseek({})", nfs_get_error(gNfsConnection.GetNfsContext()));
  }
  return offset;
}

int64_t CNFSFile::GetLength()
{
  if (m_pFileHandle == NULL) return 0;
  return m_fileSize;
}

bool CNFSFile::Open(const CURL& url)
{
  Close();
  // we can't open files like nfs://file.f or nfs://server/file.f
  // if a file matches the if below return false, it can't exist on a nfs share.
  if (!IsValidFile(url.GetFileName()))
  {
    CLog::Log(LOGINFO, "NFS: Bad URL : '{}'", url.GetFileName());
    return false;
  }

  std::string filename;

  std::unique_lock lock(gNfsConnection);

  if (!gNfsConnection.Connect(url, filename))
    return false;

  m_pNfsContext = gNfsConnection.GetNfsContext();
  m_exportPath = gNfsConnection.GetContextMapId();

  int ret = nfs_open(m_pNfsContext, filename.c_str(), O_RDONLY, &m_pFileHandle);

  if (ret == NFS4ERR_EXPIRED) // client session expired due no activity/keep alive
  {
    CLog::Log(LOGERROR,
              "CNFSFile::Open: Unable to open file - trying again with a new context: error: '{}'",
              nfs_get_error(m_pNfsContext));

    gNfsConnection.Deinit();
    m_pNfsContext = gNfsConnection.GetNfsContext();
    m_exportPath = gNfsConnection.GetContextMapId();
    ret = nfs_open(m_pNfsContext, filename.c_str(), O_RDONLY, &m_pFileHandle);
  }

  if (ret != 0)
  {
    CLog::Log(LOGERROR, "CNFSFile::Open: Unable to open file: '{}' error: '{}'", url.GetFileName(),
              nfs_get_error(m_pNfsContext));

    m_pNfsContext = nullptr;
    m_exportPath.clear();
    return false;
  }

  CLog::Log(LOGDEBUG, "CNFSFile::Open - opened {}", url.GetFileName());
  m_url=url;

  struct __stat64 tmpBuffer;

  // nfs_open succeeds on directories, which lets libdvdread / libbluray
  // mis-classify a folder structure (DVD VIDEO_TS, Bluray BDMV) as a disc image
  // and run UDF/BDMV parsing on it, which then fails. Reject directories here
  // so callers fall back to file-by-file mode, the correct behaviour for folder
  // structures on remote VFS shares.
  if (Stat(&tmpBuffer) != 0 || S_ISDIR(tmpBuffer.st_mode))
  {
    m_url.Reset();
    Close();
    return false;
  }

  m_fileSize = tmpBuffer.st_size;//cache the size of this file
  // We've successfully opened the file!
  return true;
}

bool CNFSFile::OpenPrivate(const CURL& url)
{
  Close();
  if (!IsValidFile(url.GetFileName()))
    return false;

  std::string exportPath;
  std::string filename;
  std::string server;
  if (!gNfsConnection.PreparePrivateConnection(url, exportPath, filename, server))
    return false;

  std::unique_lock lock(gNfsConnection);
  auto* context = nfs_init_context();
  if (!context)
    return false;

  gNfsConnection.ConfigureContext(context);
  if (nfs_mount(context, server.c_str(), exportPath.c_str()) != 0)
  {
    CLog::Log(LOGERROR, "NFS: Failed to mount private stream context {} ({})", exportPath,
              nfs_get_error(context));
    nfs_destroy_context(context);
    return false;
  }

  struct nfsfh* fileHandle = nullptr;
  if (nfs_open(context, filename.c_str(), O_RDONLY, &fileHandle) != 0 || !fileHandle)
  {
    CLog::Log(LOGERROR, "NFS: Failed to open private stream context {} ({})", url.GetFileName(),
              nfs_get_error(context));
    nfs_destroy_context(context);
    return false;
  }

  nfs_stat_64 statBuffer = {};
  if (nfs_fstat64(context, fileHandle, &statBuffer) != 0 || S_ISDIR(statBuffer.nfs_mode))
  {
    nfs_close(context, fileHandle);
    nfs_destroy_context(context);
    return false;
  }

  m_pNfsContext = context;
  m_pFileHandle = fileHandle;
  m_exportPath = url.GetHostName() + exportPath;
  m_url = url;
  m_fileSize = statBuffer.nfs_size;
  m_nextReadOffset = 0;
  m_privateReadChunkSize = nfs_get_readmax(context);
  if (m_privateReadChunkSize == 0)
    m_privateReadChunkSize = gNfsConnection.GetMaxReadChunkSize();
  m_privateContext = true;
  m_privateContextUsable = true;
  gNfsConnection.resetKeepAlive(m_exportPath, m_pNfsContext, m_pFileHandle);
  return true;
}

bool CNFSFile::EnsurePrivateContext()
{
#if defined(TARGET_WINDOWS)
  return false;
#else
  if (!m_privateContext)
    return true;
  if (m_privateContextUsable && m_pNfsContext && m_pFileHandle)
    return true;
  if (m_transportCancellation && m_transportCancellation->IsCancelled())
    return false;

  // A context disconnected to retire a cancelled request is never reused.
  // The next authorised source operation establishes a fresh context.
  return OpenPrivate(m_url);
#endif
}

bool CNFSFile::Open(const CURL& url,
                    const SourceOperationIdentity& operation,
                    FileOperationResult& result)
{
  if (!operation.generation.IsCurrent())
  {
    SetOperationResult(result, operation, {FileOperationStatusCode::STALE, 0, 0});
    return false;
  }

#if !defined(TARGET_WINDOWS)
  const bool opened = OpenPrivate(url);
#else
  const bool opened = Open(url);
#endif
  const auto status = !operation.generation.IsCurrent()
                          ? FileOperationStatusCode::STALE
                          : (opened ? FileOperationStatusCode::SUCCESS
                                    : FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE);
  SetOperationResult(result, operation, {status, 0, 0});
  return opened && operation.generation.IsCurrent();
}

void CNFSFile::AsyncCallback(int status,
                             struct nfs_context* context,
                             void* data,
                             void* privateData)
{
  auto* completion = static_cast<AsyncCompletion*>(privateData);
  completion->status = status;
  completion->bytes = status;
  if (completion->capturePosition && status >= 0 && data)
    completion->position = *static_cast<uint64_t*>(data);
  completion->complete = true;
}

void CNFSFile::DrainWakePipe() const
{
#if !defined(TARGET_WINDOWS)
  if (m_wakePipe[0] < 0)
    return;

  char buffer[32];
  while (read(m_wakePipe[0], buffer, sizeof(buffer)) > 0)
  {
  }
#endif
}

bool CNFSFile::WaitForAsync(AsyncCompletion& completion,
                            const SourceOperationIdentity& operation)
{
#if defined(TARGET_WINDOWS)
  return false;
#else
  while (!completion.complete)
  {
    if (!operation.generation.IsCurrent() ||
        (m_transportCancellation && m_transportCancellation->IsCancelled()))
    {
      rpc_disconnect(nfs_get_rpc_context(m_pNfsContext), "Kodi operation cancelled");
      m_privateContextUsable = false;
      if (!completion.complete)
      {
        completion.status = -EINTR;
        completion.complete = true;
      }
      break;
    }

    struct pollfd fds[2]{};
    fds[0].fd = nfs_get_fd(m_pNfsContext);
    fds[0].events = static_cast<short>(nfs_which_events(m_pNfsContext));
    nfds_t count = 1;
    if (m_wakePipe[0] >= 0)
    {
      fds[1].fd = m_wakePipe[0];
      fds[1].events = POLLIN;
      count = 2;
    }

    // The async API's poll timeout is the library-defined service cadence for
    // timeout/retransmission processing. The wake pipe remains the cancellation
    // path, so cancellation does not wait for this cadence.
    const int timeout = nfs_get_poll_timeout(m_pNfsContext);
    const int ret = poll(fds, count, timeout);
    if (ret < 0)
    {
      if (errno == EINTR)
        continue;
      completion.status = -EIO;
      completion.complete = true;
      m_privateContextUsable = false;
      break;
    }

    if (count == 2 && fds[1].revents != 0)
    {
      DrainWakePipe();
      if (!operation.generation.IsCurrent() ||
          (m_transportCancellation && m_transportCancellation->IsCancelled()))
      {
        rpc_disconnect(nfs_get_rpc_context(m_pNfsContext), "Kodi operation cancelled");
        m_privateContextUsable = false;
        if (!completion.complete)
        {
          completion.status = -EINTR;
          completion.complete = true;
        }
        break;
      }
    }

    const short revents = ret > 0 ? fds[0].revents : 0;
    if (nfs_service(m_pNfsContext, revents) < 0 && !completion.complete)
    {
      completion.status = -EIO;
      completion.complete = true;
      m_privateContextUsable = false;
    }
  }

  return completion.complete;
#endif
}

ssize_t CNFSFile::ExecuteAsyncRead(void* buffer,
                                   size_t size,
                                   uint64_t offset,
                                   const SourceOperationIdentity& operation,
                                   AsyncCompletion& completion,
                                   std::vector<uint8_t>& operationBuffer)
{
#if defined(TARGET_WINDOWS)
  return -1;
#else
  operationBuffer.resize(size);
  DrainWakePipe();
  CLog::Log(LOGDEBUG,
            "NETN8 NFS READ generation={} operation={} offset={} requestedBytes={} state=SUBMITTED",
            operation.generation.Value(), operation.sequence, offset, size);
  if (nfs_pread_async(m_pNfsContext, m_pFileHandle, operationBuffer.data(), size, offset,
                      &CNFSFile::AsyncCallback, &completion) != 0)
  {
    completion.status = -EIO;
    completion.complete = true;
    return -1;
  }

  if (!WaitForAsync(completion, operation) || completion.status < 0)
  {
    CLog::Log(LOGDEBUG,
              "NETN8 NFS READ completion generation={} operation={} offset={} bytes={} "
              "classification={} state=RETIRED",
              operation.generation.Value(), operation.sequence, offset, completion.bytes,
              (m_transportCancellation && m_transportCancellation->IsCancelled())
                  ? "CANCELLED"
                  : (!operation.generation.IsCurrent() ? "STALE" : "TERMINAL_TRANSPORT_FAILURE"));
    return -1;
  }

  if (!operation.generation.IsCurrent() ||
      (m_transportCancellation && m_transportCancellation->IsCancelled()))
    return -1;

  const ssize_t bytes = completion.bytes;
  if (bytes > 0)
    std::memcpy(buffer, operationBuffer.data(), static_cast<size_t>(bytes));
  CLog::Log(LOGDEBUG,
            "NETN8 NFS READ completion generation={} operation={} offset={} bytes={} "
            "classification={} state=RETIRED",
            operation.generation.Value(), operation.sequence, offset, bytes,
            bytes == 0 ? "END_OF_INPUT" : "SUCCESS");
  return bytes;
#endif
}

bool CNFSFile::ExecuteAsyncSeek(int64_t position,
                                int whence,
                                const SourceOperationIdentity& operation,
                                AsyncCompletion& completion)
{
#if defined(TARGET_WINDOWS)
  return false;
#else
  completion.capturePosition = true;
  DrainWakePipe();
  CLog::Log(LOGDEBUG,
            "NETN8 NFS SEEK generation={} operation={} requestedPosition={} state=SUBMITTED",
            operation.generation.Value(), operation.sequence, position);
  if (nfs_lseek_async(m_pNfsContext, m_pFileHandle, position, whence,
                      &CNFSFile::AsyncCallback, &completion) != 0)
    return false;

  const bool completed = WaitForAsync(completion, operation);
  const bool accepted = completed && completion.status >= 0 &&
                        operation.generation.IsCurrent() &&
                        !(m_transportCancellation && m_transportCancellation->IsCancelled());
  CLog::Log(LOGDEBUG,
            "NETN8 NFS SEEK completion generation={} operation={} requestedPosition={} "
            "establishedPosition={} classification={} state=RETIRED",
            operation.generation.Value(), operation.sequence, position, completion.position,
            accepted ? "SUCCESS"
                     : ((m_transportCancellation && m_transportCancellation->IsCancelled())
                            ? "CANCELLED"
                            : (!operation.generation.IsCurrent() ? "STALE"
                                                                  : "TERMINAL_TRANSPORT_FAILURE")));
  return accepted;
#endif
}

bool CNFSFile::Exists(const CURL& url)
{
  return Stat(url,NULL) == 0;
}

int CNFSFile::Stat(struct __stat64* buffer)
{
  return Stat(m_url,buffer);
}


int CNFSFile::Stat(const CURL& url, struct __stat64* buffer)
{
  int ret = 0;

#if !defined(TARGET_WINDOWS)
  if (m_privateContext && url == m_url)
  {
    std::unique_lock lock(gNfsConnection);
    if (!m_pNfsContext || !m_pFileHandle)
      return -1;

    nfs_stat_64 tmpBuffer = {};
    ret = nfs_fstat64(m_pNfsContext, m_pFileHandle, &tmpBuffer);
    if (ret == 0 && buffer)
    {
      *buffer = {};
      buffer->st_dev = tmpBuffer.nfs_dev;
      buffer->st_ino = tmpBuffer.nfs_ino;
      buffer->st_mode = tmpBuffer.nfs_mode;
      buffer->st_nlink = tmpBuffer.nfs_nlink;
      buffer->st_uid = tmpBuffer.nfs_uid;
      buffer->st_gid = tmpBuffer.nfs_gid;
      buffer->st_rdev = tmpBuffer.nfs_rdev;
      buffer->st_size = tmpBuffer.nfs_size;
      buffer->st_atime = tmpBuffer.nfs_atime;
      buffer->st_mtime = tmpBuffer.nfs_mtime;
      buffer->st_ctime = tmpBuffer.nfs_ctime;
    }
    return ret;
  }
#endif

  std::unique_lock lock(gNfsConnection);
  std::string filename;

  if(!gNfsConnection.Connect(url,filename))
    return -1;

  nfs_stat_64 tmpBuffer = {};

  ret = nfs_stat64(gNfsConnection.GetNfsContext(), filename.c_str(), &tmpBuffer);

  //if buffer == NULL we where called from Exists - in that case don't spam the log with errors
  if (ret != 0 && buffer != NULL)
  {
    CLog::Log(LOGERROR, "NFS: Failed to stat({}) {}", url.GetFileName(),
              nfs_get_error(gNfsConnection.GetNfsContext()));
    ret = -1;
  }
  else
  {
    if (buffer)
    {
      *buffer = {};
      buffer->st_dev = tmpBuffer.nfs_dev;
      buffer->st_ino = tmpBuffer.nfs_ino;
      buffer->st_mode = tmpBuffer.nfs_mode;
      buffer->st_nlink = tmpBuffer.nfs_nlink;
      buffer->st_uid = tmpBuffer.nfs_uid;
      buffer->st_gid = tmpBuffer.nfs_gid;
      buffer->st_rdev = tmpBuffer.nfs_rdev;
      buffer->st_size = tmpBuffer.nfs_size;
      buffer->st_atime = tmpBuffer.nfs_atime;
      buffer->st_mtime = tmpBuffer.nfs_mtime;
      buffer->st_ctime = tmpBuffer.nfs_ctime;
    }
  }
  return ret;
}

ssize_t CNFSFile::Read(void *lpBuf, size_t uiBufSize)
{
  if (uiBufSize > SSIZE_MAX)
    uiBufSize = SSIZE_MAX;

#if !defined(TARGET_WINDOWS)
  if (m_privateContext)
  {
    if (!EnsurePrivateContext())
      return -1;

    std::unique_lock lock(gNfsConnection);
    if (m_pFileHandle == nullptr || m_pNfsContext == nullptr)
      return -1;

    const ssize_t bytes = nfs_pread(m_pNfsContext, m_pFileHandle, lpBuf, uiBufSize,
                                    m_nextReadOffset);
    if (bytes > 0)
      m_nextReadOffset += static_cast<uint64_t>(bytes);
    lock.unlock();
    gNfsConnection.resetKeepAlive(m_exportPath, m_pNfsContext, m_pFileHandle);
    return bytes;
  }
#endif

  ssize_t numberOfBytesRead = 0;
  std::unique_lock lock(gNfsConnection);

  if (m_pFileHandle == NULL || m_pNfsContext == NULL )
    return -1;
#ifdef LIBNFS_API_V2
  numberOfBytesRead = nfs_read(m_pNfsContext, m_pFileHandle, lpBuf, uiBufSize);
#else
  numberOfBytesRead = nfs_read(m_pNfsContext, m_pFileHandle, uiBufSize, (char *)lpBuf);
#endif

  lock.unlock(); //no need to keep the connection lock after that

  gNfsConnection.resetKeepAlive(m_exportPath, m_pNfsContext,
                                m_pFileHandle); // triggers keep alive timer reset for this filehandle

  //something went wrong ...
  if (numberOfBytesRead < 0)
    CLog::Log(LOGERROR, "{} - Error( {}, {} )", __FUNCTION__, (int64_t)numberOfBytesRead,
              nfs_get_error(m_pNfsContext));

  return numberOfBytesRead;
}

ssize_t CNFSFile::Read(void* lpBuf,
                       size_t uiBufSize,
                       const SourceOperationIdentity& operation,
                       FileOperationResult& result)
{
  if (!operation.generation.IsCurrent())
  {
    SetOperationResult(result, operation, {FileOperationStatusCode::STALE, 0, 0});
    return -1;
  }
  if (m_transportCancellation && m_transportCancellation->IsCancelled())
  {
    SetOperationResult(result, operation, {FileOperationStatusCode::CANCELLED, 0, 0});
    return -1;
  }

#if !defined(TARGET_WINDOWS)
  if (m_privateContext)
  {
    if (!EnsurePrivateContext())
    {
      const auto status = m_transportCancellation && m_transportCancellation->IsCancelled()
                              ? FileOperationStatusCode::CANCELLED
                              : FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE;
      SetOperationResult(result, operation, {status, -EIO, 0});
      return -1;
    }

    std::unique_lock lock(gNfsConnection);
    if (!m_pNfsContext || !m_pFileHandle ||
        (m_transportCancellation && m_transportCancellation->IsCancelled()))
    {
      SetOperationResult(result, operation, {FileOperationStatusCode::CANCELLED, -EINTR, 0});
      return -1;
    }

    AsyncCompletion completion;
    std::vector<uint8_t> operationBuffer;
    const uint64_t offset = m_nextReadOffset;
    const ssize_t bytes = ExecuteAsyncRead(lpBuf, uiBufSize, offset, operation, completion,
                                           operationBuffer);
    const auto status = !operation.generation.IsCurrent()
                            ? FileOperationStatusCode::STALE
                            : ((m_transportCancellation && m_transportCancellation->IsCancelled())
                                   ? FileOperationStatusCode::CANCELLED
                                   : (bytes > 0
                                          ? FileOperationStatusCode::SUCCESS
                                          : (bytes == 0 ? FileOperationStatusCode::END_OF_INPUT
                                                        : FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE)));
    if (status == FileOperationStatusCode::SUCCESS)
      m_nextReadOffset += static_cast<uint64_t>(bytes);
    SetOperationResult(result, operation,
                       {status, bytes < 0 ? completion.status : 0, 0});
    if (status == FileOperationStatusCode::SUCCESS ||
        status == FileOperationStatusCode::END_OF_INPUT)
      gNfsConnection.resetKeepAlive(m_exportPath, m_pNfsContext, m_pFileHandle);
    return status == FileOperationStatusCode::SUCCESS
               ? bytes
               : (status == FileOperationStatusCode::END_OF_INPUT ? 0 : -1);
  }
#endif

  const ssize_t bytes = Read(lpBuf, uiBufSize);
  const auto status = !operation.generation.IsCurrent()
                          ? FileOperationStatusCode::STALE
                          : (m_transportCancellation && m_transportCancellation->IsCancelled()
                                 ? FileOperationStatusCode::CANCELLED
                                 : (bytes > 0
                                        ? FileOperationStatusCode::SUCCESS
                                        : (bytes == 0 ? FileOperationStatusCode::END_OF_INPUT
                                                      : FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE)));
  SetOperationResult(result, operation, {status, bytes < 0 ? static_cast<int>(bytes) : 0, 0});
  return operation.generation.IsCurrent() && status == FileOperationStatusCode::SUCCESS ? bytes
                                                                                          : (status == FileOperationStatusCode::END_OF_INPUT ? 0 : -1);
}

int64_t CNFSFile::Seek(int64_t iFilePosition, int iWhence)
{
#if !defined(TARGET_WINDOWS)
  if (m_privateContext)
  {
    if (!EnsurePrivateContext())
      return -1;

    std::unique_lock lock(gNfsConnection);
    if (m_pFileHandle == nullptr || m_pNfsContext == nullptr)
      return -1;

    uint64_t offset = 0;
    const int ret = nfs_lseek(m_pNfsContext, m_pFileHandle, iFilePosition, iWhence, &offset);
    if (ret < 0)
      return -1;
    m_nextReadOffset = offset;
    lock.unlock();
    gNfsConnection.resetKeepAlive(m_exportPath, m_pNfsContext, m_pFileHandle);
    return static_cast<int64_t>(offset);
  }
#endif

  int ret = 0;
  uint64_t offset = 0;

  std::unique_lock lock(gNfsConnection);
  if (m_pFileHandle == NULL || m_pNfsContext == NULL) return -1;


  ret = nfs_lseek(m_pNfsContext, m_pFileHandle, iFilePosition, iWhence, &offset);
  if (ret < 0)
  {
    CLog::Log(LOGERROR, "{} - Error( seekpos: {}, whence: {}, fsize: {}, {})", __FUNCTION__,
              iFilePosition, iWhence, m_fileSize, nfs_get_error(m_pNfsContext));
    return -1;
  }
  return (int64_t)offset;
}

int64_t CNFSFile::Seek(int64_t iFilePosition,
                       int iWhence,
                       const SourceOperationIdentity& operation,
                       FileOperationResult& result)
{
  if (!operation.generation.IsCurrent())
  {
    SetOperationResult(result, operation, {FileOperationStatusCode::STALE, 0, 0});
    return -1;
  }
  if (m_transportCancellation && m_transportCancellation->IsCancelled())
  {
    SetOperationResult(result, operation, {FileOperationStatusCode::CANCELLED, 0, 0});
    return -1;
  }

#if !defined(TARGET_WINDOWS)
  if (m_privateContext)
  {
    if (!EnsurePrivateContext())
    {
      const auto status = m_transportCancellation && m_transportCancellation->IsCancelled()
                              ? FileOperationStatusCode::CANCELLED
                              : FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE;
      SetOperationResult(result, operation, {status, -EIO, 0});
      return -1;
    }

    std::unique_lock lock(gNfsConnection);
    if (!m_pNfsContext || !m_pFileHandle ||
        (m_transportCancellation && m_transportCancellation->IsCancelled()))
    {
      SetOperationResult(result, operation, {FileOperationStatusCode::CANCELLED, -EINTR, 0});
      return -1;
    }

    AsyncCompletion completion;
    const bool completed = ExecuteAsyncSeek(iFilePosition, iWhence, operation, completion);
    const int64_t position = static_cast<int64_t>(completion.position);
    const bool exact = completed && (iWhence != SEEK_SET || position == iFilePosition);
    const auto status = !operation.generation.IsCurrent()
                            ? FileOperationStatusCode::STALE
                            : ((m_transportCancellation && m_transportCancellation->IsCancelled())
                                   ? FileOperationStatusCode::CANCELLED
                                   : (exact ? FileOperationStatusCode::SUCCESS
                                            : FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE));
    if (status == FileOperationStatusCode::SUCCESS)
      m_nextReadOffset = static_cast<uint64_t>(position);
    SetOperationResult(result, operation,
                       {status, status == FileOperationStatusCode::SUCCESS ? 0 : completion.status, 0});
    if (status == FileOperationStatusCode::SUCCESS)
      gNfsConnection.resetKeepAlive(m_exportPath, m_pNfsContext, m_pFileHandle);
    return status == FileOperationStatusCode::SUCCESS ? position : -1;
  }
#endif

  const int64_t position = Seek(iFilePosition, iWhence);
  const auto status = !operation.generation.IsCurrent()
                          ? FileOperationStatusCode::STALE
                          : (m_transportCancellation && m_transportCancellation->IsCancelled()
                                 ? FileOperationStatusCode::CANCELLED
                                 : (position == iFilePosition ? FileOperationStatusCode::SUCCESS
                                                               : FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE));
  SetOperationResult(result, operation, {status, position < 0 ? static_cast<int>(position) : 0, 0});
  return operation.generation.IsCurrent() && status == FileOperationStatusCode::SUCCESS ? position : -1;
}

int CNFSFile::Truncate(int64_t iSize)
{
  int ret = 0;

  std::unique_lock lock(gNfsConnection);
  if (m_pFileHandle == NULL || m_pNfsContext == NULL) return -1;


  ret = nfs_ftruncate(m_pNfsContext, m_pFileHandle, iSize);
  if (ret < 0)
  {
    CLog::Log(LOGERROR, "{} - Error( ftruncate: {}, fsize: {}, {})", __FUNCTION__, iSize,
              m_fileSize, nfs_get_error(m_pNfsContext));
    return -1;
  }
  return ret;
}

void CNFSFile::RetirePrivateContext()
{
#if !defined(TARGET_WINDOWS)
  if (!m_privateContext)
    return;

  if (m_pFileHandle)
    gNfsConnection.removeFromKeepAliveList(m_pFileHandle);

  if (m_pFileHandle && m_pNfsContext && m_privateContextUsable)
  {
    if (nfs_close(m_pNfsContext, m_pFileHandle) < 0)
    {
      CLog::Log(LOGDEBUG, "NFS: private stream close after operation retirement failed ({})",
                nfs_get_error(m_pNfsContext));
    }
  }

  if (m_pNfsContext)
    nfs_destroy_context(m_pNfsContext);
  m_pFileHandle = nullptr;
  m_pNfsContext = nullptr;
  m_privateContextUsable = false;
#endif
}

void CNFSFile::Close()
{
  // FileCache normally joins its worker before closing the source. Keep the
  // direct CNFSFile lifecycle safe as well: an outstanding private async
  // request must be cancelled before Close waits for the owner lock.
#if !defined(TARGET_WINDOWS)
  if (m_privateContext && m_privateContextUsable)
    RequestCancel();
#endif

  std::unique_lock lock(gNfsConnection);

#if !defined(TARGET_WINDOWS)
  if (m_privateContext)
  {
    CLog::Log(LOGDEBUG, "CNFSFile::Close retiring private file {}", m_url.GetFileName());
    RetirePrivateContext();
    m_privateContext = false;
    m_fileSize = 0;
    m_exportPath.clear();
    m_nextReadOffset = 0;
    return;
  }
#endif

  if (m_pFileHandle != NULL && m_pNfsContext != NULL)
  {
    int ret = 0;
    CLog::Log(LOGDEBUG, "CNFSFile::Close closing file {}", m_url.GetFileName());
    // remove it from keep alive list before closing
    // so keep alive code doesn't process it anymore
    gNfsConnection.removeFromKeepAliveList(m_pFileHandle);
    ret = nfs_close(m_pNfsContext, m_pFileHandle);

	  if (ret < 0)
    {
      CLog::Log(LOGERROR, "Failed to close({}) - {}", m_url.GetFileName(),
                nfs_get_error(m_pNfsContext));
    }
    m_pFileHandle = NULL;
    m_pNfsContext = NULL;
    m_fileSize = 0;
    m_exportPath.clear();
  }
}

void CNFSFile::SetTransportCancellation(
    const std::shared_ptr<CTransportCancellation>& cancellation)
{
  m_transportCancellation = cancellation ? cancellation : std::make_shared<CTransportCancellation>();
}

void CNFSFile::RequestCancel()
{
  if (m_transportCancellation)
    m_transportCancellation->Cancel();

#if !defined(TARGET_WINDOWS)
  if (m_wakePipe[1] >= 0)
  {
    const char signal = 1;
    static_cast<void>(write(m_wakePipe[1], &signal, sizeof(signal)));
  }
#endif
}

//this was a bitch!
//for nfs write to work we have to write chunked
//otherwise this could crash on big files
ssize_t CNFSFile::Write(const void* lpBuf, size_t uiBufSize)
{
  size_t numberOfBytesWritten = 0;
  int writtenBytes = 0;
  size_t leftBytes = uiBufSize;
  //clamp max write chunksize to 32kb - fixme - this might be superfluous with future libnfs versions
  size_t chunkSize = gNfsConnection.GetMaxWriteChunkSize() > 32768 ? 32768 : (size_t)gNfsConnection.GetMaxWriteChunkSize();

  std::unique_lock lock(gNfsConnection);

  if (m_pFileHandle == NULL || m_pNfsContext == NULL) return -1;

  //write as long as some bytes are left to be written
  while( leftBytes )
  {
    //the last chunk could be smalle than chunksize
    if(leftBytes < chunkSize)
    {
      chunkSize = leftBytes;//write last chunk with correct size
    }
#ifdef LIBNFS_API_V2
    writtenBytes = nfs_write(m_pNfsContext, m_pFileHandle,
                             static_cast<const char*>(lpBuf) + numberOfBytesWritten, chunkSize);
#else
    //write chunk
    //! @bug libnfs < 2.0.0 isn't const correct
    writtenBytes = nfs_write(m_pNfsContext,
                                  m_pFileHandle,
                                  chunkSize,
                                  const_cast<char*>((const char *)lpBuf) + numberOfBytesWritten);
#endif
    //decrease left bytes
    leftBytes-= writtenBytes;
    //increase overall written bytes
    numberOfBytesWritten += writtenBytes;

    //danger - something went wrong
    if (writtenBytes < 0)
    {
      CLog::Log(LOGERROR, "Failed to pwrite({}) {}", m_url.GetFileName(),
                nfs_get_error(m_pNfsContext));
      if (numberOfBytesWritten == 0)
        return -1;

      break;
    }
  }
  //return total number of written bytes
  return numberOfBytesWritten;
}

bool CNFSFile::Delete(const CURL& url)
{
  int ret = 0;
  std::unique_lock lock(gNfsConnection);
  std::string filename;

  if(!gNfsConnection.Connect(url, filename))
    return false;


  ret = nfs_unlink(gNfsConnection.GetNfsContext(), filename.c_str());

  if(ret != 0)
  {
    CLog::Log(LOGERROR, "{} - Error( {} )", __FUNCTION__,
              nfs_get_error(gNfsConnection.GetNfsContext()));
  }
  return (ret == 0);
}

bool CNFSFile::Rename(const CURL& url, const CURL& urlnew)
{
  int ret = 0;
  std::unique_lock lock(gNfsConnection);
  std::string strFile;

  if(!gNfsConnection.Connect(url,strFile))
    return false;

  std::string strFileNew;
  std::string strDummy;
  gNfsConnection.splitUrlIntoExportAndPath(urlnew, strDummy, strFileNew);

  ret = nfs_rename(gNfsConnection.GetNfsContext() , strFile.c_str(), strFileNew.c_str());

  if(ret != 0)
  {
    CLog::Log(LOGERROR, "{} - Error( {} )", __FUNCTION__,
              nfs_get_error(gNfsConnection.GetNfsContext()));
  }
  return (ret == 0);
}

bool CNFSFile::OpenForWrite(const CURL& url, bool bOverWrite)
{
  int ret = 0;
  // we can't open files like nfs://file.f or nfs://server/file.f
  // if a file matches the if below return false, it can't exist on a nfs share.
  if (!IsValidFile(url.GetFileName())) return false;

  Close();
  std::unique_lock lock(gNfsConnection);
  std::string filename;

  if(!gNfsConnection.Connect(url,filename))
    return false;

  m_pNfsContext = gNfsConnection.GetNfsContext();
  m_exportPath = gNfsConnection.GetContextMapId();

  if (bOverWrite)
  {
    CLog::Log(LOGWARNING, "FileNFS::OpenForWrite() called with overwriting enabled! - {}",
              filename);
  }

  // nfs_open2 handles both creation and open atomically;
  const int flags = bOverWrite ? O_CREAT | O_RDWR | O_EXCL : O_RDWR;
  const int mode = bOverWrite ? S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH : 0;
  ret = nfs_open2(m_pNfsContext, filename.c_str(), flags, mode, &m_pFileHandle);

  if (ret || m_pFileHandle == NULL)
  {
    // write error to logfile
    CLog::Log(LOGERROR, "CNFSFile::Open: Unable to open file : '{}' error : '{}'", filename,
              nfs_get_error(gNfsConnection.GetNfsContext()));
    m_pNfsContext = NULL;
    m_exportPath.clear();
    return false;
  }
  m_url=url;

  struct __stat64 tmpBuffer = {};

  //only stat if file was not created
  if(!bOverWrite)
  {
    if(Stat(&tmpBuffer))
    {
      m_url.Reset();
      Close();
      return false;
    }
    m_fileSize = tmpBuffer.st_size;//cache filesize of this file
  }
  else//file was created - filesize is zero
  {
    m_fileSize = 0;
  }

  // We've successfully opened the file!
  return true;
}

bool CNFSFile::IsValidFile(const std::string& strFileName)
{
  if (strFileName.find('/') == std::string::npos || /* doesn't have sharename */
      StringUtils::EndsWith(strFileName, "/.") || /* not current folder */
      StringUtils::EndsWith(strFileName, "/.."))  /* not parent folder */
    return false;
  return true;
}
