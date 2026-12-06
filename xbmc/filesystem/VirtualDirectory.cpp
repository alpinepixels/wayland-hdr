/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VirtualDirectory.h"

#include "Directory.h"
#include "DirectoryFactory.h"
#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "SourcesDirectory.h"
#include "URL.h"
#include "Util.h"
#include "storage/MediaManager.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"

using namespace XFILE;

namespace XFILE
{

CVirtualDirectory::CVirtualDirectory(void)
{
  m_flags = DIR_FLAG_ALLOW_PROMPT;
  m_allowNonLocalSources = true;
}

CVirtualDirectory::~CVirtualDirectory(void) = default;

CGetDirectoryItems::CGetDirectoryItems(const CVirtualDirectory& dir,
                                       const CURL& url,
                                       bool useDir,
                                       bool keepImpl,
                                       bool deferCache)
  : CGetDirectoryItems(dir.CreateRequest(), url, useDir, keepImpl, deferCache)
{
}

CGetDirectoryItems::CGetDirectoryItems(std::unique_ptr<CVirtualDirectory> request,
                                       const CURL& url,
                                       bool useDir,
                                       bool keepImpl,
                                       bool deferCache)
  : m_dir(std::move(request)),
    m_url(url),
    m_items(std::make_unique<CFileItemList>()),
    m_cacheWrite(deferCache ? std::make_unique<CDirectoryCache::PendingWrite>() : nullptr),
    m_useDir(useDir),
    m_keepImpl(keepImpl)
{
}

CGetDirectoryItems::~CGetDirectoryItems() = default;

void CGetDirectoryItems::Run()
{
  {
    std::lock_guard lock(m_stateMutex);
    if (m_state != State::READY && m_state != State::FAILED)
      return;
    m_state = State::RUNNING;
  }

  // Only the admitted worker touches the private listing. A failed attempt can
  // retry interactive requirements with the same backend; success is terminal.
  bool result = false;
  try
  {
    result = m_dir->GetDirectory(m_url, *m_items, m_useDir, m_keepImpl, m_cacheWrite.get());
  }
  catch (...)
  {
    std::lock_guard lock(m_stateMutex);
    if (m_state == State::RUNNING)
      m_state = State::FAILED;
    throw;
  }
  std::lock_guard lock(m_stateMutex);
  if (m_state == State::RUNNING)
    m_state = result ? State::SUCCEEDED : State::FAILED;
}

void CGetDirectoryItems::Cancel()
{
  bool notifyBackend = false;
  {
    std::lock_guard lock(m_stateMutex);
    if (m_state == State::CANCELLED || m_state == State::TAKEN)
      return;
    notifyBackend = m_state != State::SUCCEEDED;
    m_state = State::CANCELLED;
  }
  // Backend cancellation may block or call other subsystems. Never retain
  // result-transfer authority while invoking it.
  if (notifyBackend)
    m_dir->CancelDirectory();
}

bool CGetDirectoryItems::WasCancelled() const
{
  std::lock_guard lock(m_stateMutex);
  return m_state == State::CANCELLED;
}

bool CGetDirectoryItems::GetResult() const
{
  std::lock_guard lock(m_stateMutex);
  return m_state == State::SUCCEEDED;
}

std::shared_ptr<IDirectory> CGetDirectoryItems::GetDirImpl() const
{
  std::lock_guard lock(m_stateMutex);
  return m_state == State::FAILED ? m_dir->GetDirImpl() : nullptr;
}

std::unique_ptr<CFileItemList> CGetDirectoryItems::TakeResult(
    std::unique_ptr<CDirectoryCache::PendingWrite>* cacheWrite)
{
  std::lock_guard lock(m_stateMutex);
  if (m_state != State::SUCCEEDED)
    return {};

  m_state = State::TAKEN;
  if (cacheWrite)
    *cacheWrite = std::move(m_cacheWrite);
  else
    m_cacheWrite.reset();
  return std::move(m_items);
}

std::unique_ptr<CVirtualDirectory> CVirtualDirectory::CreateRequest(bool backgroundRefresh) const
{
  auto request = std::make_unique<CVirtualDirectory>();
  request->m_sources = m_sources;
  request->m_allowNonLocalSources = m_allowNonLocalSources;
  request->m_strFileMask = m_strFileMask;
  request->m_flags = m_flags & ~DIR_FLAG_BACKGROUND_REFRESH;
  if (backgroundRefresh)
    request->m_flags |= DIR_FLAG_NO_ADDON_INSTALL | DIR_FLAG_BACKGROUND_REFRESH;
  return request;
}

/*!
 \brief Add shares to the virtual directory
 \param std::vector<CMediaSource> Shares to add
 \sa CMediaSource, std::vector<CMediaSource>
 */
void CVirtualDirectory::SetSources(const std::vector<CMediaSource>& sources)
{
  m_sources = sources;
}

/*!
 \brief Retrieve the shares or the content of a directory.
 \param strPath Specifies the path of the directory to retrieve or pass an empty string to get the shares.
 \param items Content of the directory.
 \return Returns \e true, if directory access is successful.
 \note If \e strPath is an empty string, the share \e items have thumbnails and icons set, else the thumbnails
    and icons have to be set manually.
 */

bool CVirtualDirectory::GetDirectory(const CURL& url, CFileItemList &items)
{
  return GetDirectory(url, items, true, false);
}

bool CVirtualDirectory::GetDirectory(const CURL& url,
                                     CFileItemList& items,
                                     bool bUseFileDirectories,
                                     bool keepImpl,
                                     CDirectoryCache::PendingWrite* cacheWrite)
{
  if (IsCancelled())
    return false;

  std::string strPath = url.Get();
  int flags = m_flags;
  if (!bUseFileDirectories)
    flags |= DIR_FLAG_NO_FILE_DIRS;
  if (!strPath.empty() && strPath != "files://")
  {
    CURL realURL = URIUtils::SubstitutePath(url);
    auto directory = GetDirImpl();
    if (!directory)
    {
      directory.reset(CDirectoryFactory::Create(realURL));
      if (!PublishDirImpl(directory))
        return false;
    }
    CDirectory::CHints hints;
    hints.mask = m_strFileMask;
    hints.flags = flags;
    hints.cacheWrite = cacheWrite;
    bool ret = CDirectory::GetDirectory(url, directory, items, hints);
    if (!keepImpl)
      ReleaseDirImpl();
    return ret && !IsCancelled();
  }

  // if strPath is blank, clear the list (to avoid parent items showing up)
  if (strPath.empty())
    items.Clear();

  // return the root listing
  items.SetPath(strPath);

  // grab our shares
  std::vector<CMediaSource> shares;
  GetSources(shares);
  CSourcesDirectory dir;
  return dir.GetDirectory(shares, items) && !IsCancelled();
}

void CVirtualDirectory::CancelDirectory()
{
  std::shared_ptr<IDirectory> directory;
  {
    std::lock_guard lock(m_cancelMutex);
    if (m_cancelRequested)
      return;
    m_cancelRequested = true;
    directory = m_pDir.load();
  }
  if (directory)
    directory->CancelDirectory();
}

bool CVirtualDirectory::IsCancelled() const
{
  std::lock_guard lock(m_cancelMutex);
  return m_cancelRequested;
}

bool CVirtualDirectory::PublishDirImpl(const std::shared_ptr<IDirectory>& directory)
{
  std::lock_guard lock(m_cancelMutex);
  if (m_cancelRequested)
    return false;
  m_pDir.store(directory);
  return true;
}

/*!
 \brief Is the share \e strPath in the virtual directory.
 \param strPath Share to test
 \return Returns \e true, if share is in the virtual directory.
 \note The parameter \e strPath can not be a share with directory. Eg. "iso9660://dir" will return \e false.
    It must be "iso9660://".
 */
bool CVirtualDirectory::IsSource(const std::string& strPath,
                                 std::vector<CMediaSource>* sources,
                                 std::string* name) const
{
  std::string strPathCpy = strPath;
  StringUtils::TrimRight(strPathCpy, "/\\");

  // just to make sure there's no mixed slashing in share/default defines
  // ie. f:/video and f:\video was not be recognised as the same directory,
  // resulting in navigation to a lower directory then the share.
  if(URIUtils::IsDOSPath(strPathCpy))
    StringUtils::Replace(strPathCpy, '/', '\\');

  std::vector<CMediaSource> shares;
  if (sources)
    shares = *sources;
  else
    GetSources(shares);
  for (int i = 0; i < (int)shares.size(); ++i)
  {
    const CMediaSource& share = shares.at(i);
    std::string strShare = share.strPath;
    StringUtils::TrimRight(strShare, "/\\");
    if(URIUtils::IsDOSPath(strShare))
      StringUtils::Replace(strShare, '/', '\\');
    if (strShare == strPathCpy)
    {
      if (name)
        *name = share.strName;
      return true;
    }
  }
  return false;
}

/*!
 \brief Is the share \e path in the virtual directory.
 \param path Share to test
 \return Returns \e true, if share is in the virtual directory.
 \note The parameter \e path CAN be a share with directory. Eg. "iso9660://dir" will
       return the same as "iso9660://".
 */
bool CVirtualDirectory::IsInSource(const std::string &path) const
{
  bool isSourceName;
  std::vector<CMediaSource> shares;
  GetSources(shares);
  int iShare = CUtil::GetMatchingSource(path, shares, isSourceName);
  if (URIUtils::IsOnDVD(path))
  { // check to see if our share path is still available and of the same type, as it changes during autodetect
    // and GetMatchingSource() is too naive at it's matching
    for (unsigned int i = 0; i < shares.size(); i++)
    {
      CMediaSource &share = shares[i];
      if (URIUtils::IsOnDVD(share.strPath) &&
          URIUtils::PathHasParent(path, share.strPath))
        return true;
    }
    return false;
  }
  //! @todo May need to handle other special cases that GetMatchingSource() fails on
  return (iShare > -1);
}

void CVirtualDirectory::GetSources(std::vector<CMediaSource>& shares) const
{
  shares = m_sources;
  // add our plug n play shares

  if (m_allowNonLocalSources)
    CServiceBroker::GetMediaManager().GetRemovableDrives(shares);

#ifdef HAS_OPTICAL_DRIVE
  // and update our dvd share
  for (unsigned int i = 0; i < shares.size(); ++i)
  {
    CMediaSource& share = shares[i];
    if (share.m_iDriveType == SourceType::OPTICAL_DISC)
    {
      if (CServiceBroker::GetMediaManager().IsAudio(share.strPath, true))
      {
        share.strStatus = "Audio-CD";
        CURL url;
        url.SetProtocol("cdda");
        const std::string devicePath{
            CServiceBroker::GetMediaManager().TranslateDevicePath(share.strPath)};
        url.SetHostName(devicePath.size() == 2 && devicePath[1] == ':' ? devicePath : "local");
        share.strPath = url.Get();
        share.strDiskUniqueId = "";
      }
      else
      {
        share.strStatus = CServiceBroker::GetMediaManager().GetDiskLabel(share.strPath);
        share.strDiskUniqueId = CServiceBroker::GetMediaManager().GetDiskUniqueId(share.strPath);
        if (share.strPath.empty()) // unmounted CD
        {
          if (CServiceBroker::GetMediaManager().GetDiscPath() == "iso9660://")
            share.strPath = "iso9660://";
          else
            // share is unmounted and not iso9660, discard it
            shares.erase(shares.begin() + i--);
        }
      }
    }
  }
#endif
}
}

