/*
 *  Copyright (C) 2013 Arne Morten Kvarving
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VFSEntry.h"

#include "ServiceBroker.h"
#include "URL.h"
#include "addons/AddonEvents.h"
#include "addons/AddonManager.h"
#include "addons/addoninfo/AddonInfo.h"
#include "addons/addoninfo/AddonType.h"
#include "addons/interfaces/Filesystem.h"
#include "network/ZeroconfBrowser.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <mutex>
#include <utility>

#if defined(TARGET_WINDOWS)
#ifndef S_IFLNK
#define S_IFLNK 0120000
#endif
#ifndef S_IFBLK
#define S_IFBLK 0
#endif
#ifndef S_IFSOCK
#define S_IFSOCK 0
#endif
#ifndef S_IFREG
#define S_IFREG _S_IFREG
#endif
#ifndef S_IFCHR
#define S_IFCHR _S_IFCHR
#endif
#ifndef S_IFDIR
#define S_IFDIR _S_IFDIR
#endif
#ifndef S_IFIFO
#define S_IFIFO _S_IFIFO
#endif
#endif

namespace ADDON
{

CVFSAddonCache::~CVFSAddonCache()
{
  Deinit();
}

void CVFSAddonCache::Init()
{
  CServiceBroker::GetAddonMgr().Events().Subscribe(
      this,
      [this](const AddonEvent& event)
      {
        if (typeid(event) == typeid(AddonEvents::Disabled))
        {
          for (const auto& vfs : m_addonsInstances)
          {
            if (vfs->ID() == event.addonId && !vfs->GetZeroconfType().empty())
              CZeroconfBrowser::GetInstance()->RemoveServiceType(vfs->GetZeroconfType());
          }
        }

        if (typeid(event) == typeid(AddonEvents::Enabled) ||
            typeid(event) == typeid(AddonEvents::Disabled) ||
            typeid(event) == typeid(AddonEvents::ReInstalled))
        {
          if (CServiceBroker::GetAddonMgr().HasType(event.addonId, AddonType::VFS))
            Update(event.addonId);
        }
        else if (typeid(event) == typeid(AddonEvents::UnInstalled))
        {
          Update(event.addonId);
        }
      });

  // Load all available VFS addons during Kodi start
  std::vector<AddonInfoPtr> addonInfos;
  CServiceBroker::GetAddonMgr().GetAddonInfos(addonInfos, true, AddonType::VFS);

  std::unique_lock lock(m_critSection);
  for (const auto& addonInfo : addonInfos)
  {
    auto vfs = std::make_shared<CVFSEntry>(addonInfo);
    vfs->Addon()->RegisterInformer(this);

    if (!vfs->GetZeroconfType().empty())
      CZeroconfBrowser::GetInstance()->AddServiceType(vfs->GetZeroconfType());

    m_addonsInstances.emplace_back(std::move(vfs));
  }
}

void CVFSAddonCache::Deinit()
{
  CServiceBroker::GetAddonMgr().Events().Unsubscribe(this);
}

std::vector<VFSEntryPtr> CVFSAddonCache::GetAddonInstances()
{
  std::unique_lock lock(m_critSection);
  return m_addonsInstances;
}

VFSEntryPtr CVFSAddonCache::GetAddonInstance(const std::string& strId)
{
  VFSEntryPtr addon;

  std::unique_lock lock(m_critSection);

  const auto itAddon = std::ranges::find_if(m_addonsInstances, [&strId](const VFSEntryPtr& a)
                                            { return a->ID() == strId; });

  if (itAddon != m_addonsInstances.end())
    addon = *itAddon;

  return addon;
}

bool CVFSAddonCache::IsInUse(const std::string& id)
{
  std::unique_lock lock(m_critSection);

  const auto itAddon = std::ranges::find_if(m_addonsInstances, [&id](const VFSEntryPtr& addon)
                                            { return addon->ID() == id; });
  if (itAddon != m_addonsInstances.end() && (*itAddon).use_count() > 1)
    return true;
  return false;
}

void CVFSAddonCache::Update(const std::string& id)
{
  std::vector<VFSEntryPtr> addonmap;

  // Stop used instance if present, otherwise the new becomes created on already created addon base one.
  {
    std::unique_lock lock(m_critSection);

    const auto itAddon = std::ranges::find_if(m_addonsInstances, [&id](const VFSEntryPtr& addon)
                                              { return addon->ID() == id; });

    if (itAddon != m_addonsInstances.end())
    {
      (*itAddon)->Addon()->RegisterInformer(nullptr);
      m_addonsInstances.erase(itAddon);
    }
  }

  // Create and init the new VFS addon instance
  AddonInfoPtr addonInfo = CServiceBroker::GetAddonMgr().GetAddonInfo(id, AddonType::VFS);
  if (addonInfo && !CServiceBroker::GetAddonMgr().IsAddonDisabled(id))
  {
    auto vfs = std::make_shared<CVFSEntry>(addonInfo);

    if (!vfs->GetZeroconfType().empty())
      CZeroconfBrowser::GetInstance()->AddServiceType(vfs->GetZeroconfType());

    std::unique_lock lock(m_critSection);
    m_addonsInstances.emplace_back(std::move(vfs));
  }
}

class CVFSURLWrapper
{
  public:
    explicit CVFSURLWrapper(const CURL& url)
    {
      m_strings.emplace_back(url.Get());
      m_strings.emplace_back(url.GetDomain());
      m_strings.emplace_back(url.GetHostName());
      m_strings.emplace_back(url.GetFileName());
      m_strings.emplace_back(url.GetOptions());
      m_strings.emplace_back(url.GetUserName());
      m_strings.emplace_back(url.GetPassWord());
      m_strings.emplace_back(url.GetRedacted());
      m_strings.emplace_back(url.GetShareName());
      m_strings.emplace_back(url.GetProtocol());

      m_url.url = m_strings[0].c_str();
      m_url.domain = m_strings[1].c_str();
      m_url.hostname = m_strings[2].c_str();
      m_url.filename = m_strings[3].c_str();
      m_url.port = url.GetPort();
      m_url.options = m_strings[4].c_str();
      m_url.username = m_strings[5].c_str();
      m_url.password = m_strings[6].c_str();
      m_url.redacted = m_strings[7].c_str();
      m_url.sharename = m_strings[8].c_str();
      m_url.protocol = m_strings[9].c_str();
    }

    const VFSURL& GetURL() const { return m_url; }

  private:
    VFSURL m_url;
    std::vector<std::string> m_strings;
};

namespace
{
uint32_t ToVfsOperationKind(const XFILE::SourceOperationKind kind)
{
  switch (kind)
  {
    case XFILE::SourceOperationKind::OPEN:
      return VFS_OPERATION_OPEN;
    case XFILE::SourceOperationKind::READ:
      return VFS_OPERATION_READ;
    case XFILE::SourceOperationKind::SEEK:
      return VFS_OPERATION_SEEK;
    case XFILE::SourceOperationKind::RETRY:
    case XFILE::SourceOperationKind::CLOSE:
    default:
      return VFS_OPERATION_UNKNOWN;
  }
}

XFILE::FileOperationStatusCode ToFileStatusCode(int32_t classification)
{
  switch (classification)
  {
    case VFS_RESULT_SUCCESS:
      return XFILE::FileOperationStatusCode::SUCCESS;
    case VFS_RESULT_END_OF_INPUT:
      return XFILE::FileOperationStatusCode::END_OF_INPUT;
    case VFS_RESULT_CANCELLED:
      return XFILE::FileOperationStatusCode::CANCELLED;
    case VFS_RESULT_STALE:
      return XFILE::FileOperationStatusCode::STALE;
    case VFS_RESULT_RETRYABLE_TRANSPORT_FAILURE:
      return XFILE::FileOperationStatusCode::RETRYABLE_TRANSPORT_FAILURE;
    case VFS_RESULT_TERMINAL_TRANSPORT_FAILURE:
      return XFILE::FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE;
    case VFS_RESULT_UNKNOWN:
    default:
      return XFILE::FileOperationStatusCode::UNKNOWN;
  }
}

bool IsPhysicalOperation(const XFILE::SourceOperationKind kind) noexcept
{
  return kind == XFILE::SourceOperationKind::OPEN || kind == XFILE::SourceOperationKind::READ ||
         kind == XFILE::SourceOperationKind::SEEK;
}
} // unnamed namespace

VFS_OPERATION_ID ADDON::CVFSOperationExtension::ToVfsOperation(
    const XFILE::SourceOperationIdentity& operation) noexcept
{
  return {sizeof(VFS_OPERATION_ID), KODI_VFS_OPERATIONS_ABI_VERSION,
          operation.generation.Value(), operation.sequence, operation.parent,
          ToVfsOperationKind(operation.kind), 0};
}

bool ADDON::CVFSOperationExtension::IsResultValid(
    const VFS_OPERATION_RESULT& result,
    const VFS_OPERATION_ID& operation) noexcept
{
  return result.size >= sizeof(VFS_OPERATION_RESULT) &&
         result.version == KODI_VFS_OPERATIONS_ABI_VERSION &&
         result.operation.size >= sizeof(VFS_OPERATION_ID) &&
         result.operation.version == KODI_VFS_OPERATIONS_ABI_VERSION &&
         result.operation.generation == operation.generation &&
         result.operation.sequence == operation.sequence &&
         result.operation.parent == operation.parent &&
         result.operation.kind == operation.kind;
}

XFILE::FileOperationStatus ADDON::CVFSOperationExtension::ToFileStatus(
    const VFS_OPERATION_RESULT& result) noexcept
{
  return {ToFileStatusCode(result.classification), result.native_error,
          static_cast<long>(result.protocol_status)};
}

bool ADDON::CVFSOperationExtension::Open(
    const CURL& url,
    const XFILE::SourceOperationIdentity& operation,
    XFILE::FileOperationResult& result,
    VFS_FILE_HANDLE& context) const
{
  if (!IsPhysicalOperation(operation.kind))
  {
    SetOperationResult(result, operation,
                       {XFILE::FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE, 0, 0});
    context = nullptr;
    return false;
  }

  const VFS_OPERATION_ID vfsOperation = ToVfsOperation(operation);
  VFS_OPERATION_RESULT vfsResult{};
  vfsResult.size = sizeof(vfsResult);
  vfsResult.version = KODI_VFS_OPERATIONS_ABI_VERSION;
  vfsResult.operation = vfsOperation;
  context = nullptr;

  CVFSURLWrapper urlWrapper(url);
  const auto callResult = m_table->open_operation(
      m_instance, &urlWrapper.GetURL(), &vfsOperation, &context, &vfsResult);
  if (callResult != VFS_OPERATION_CALL_OK || !IsResultValid(vfsResult, vfsOperation))
  {
    SetOperationResult(result, operation,
                       {XFILE::FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE,
                        static_cast<int>(callResult), 0});
    return false;
  }

  SetOperationResult(result, operation, ToFileStatus(vfsResult));
  if (result.status.code != XFILE::FileOperationStatusCode::SUCCESS || !context ||
      vfsResult.value != 0)
  {
    if (result.status.code == XFILE::FileOperationStatusCode::SUCCESS)
      result.status.code = XFILE::FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE;
    context = nullptr;
    return false;
  }
  return true;
}

ssize_t ADDON::CVFSOperationExtension::Read(
    VFS_FILE_HANDLE context,
    void* buffer,
    size_t bufferSize,
    const XFILE::SourceOperationIdentity& operation,
    XFILE::FileOperationResult& result) const
{
  if (!IsPhysicalOperation(operation.kind))
  {
    SetOperationResult(result, operation,
                       {XFILE::FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE, 0, 0});
    return -1;
  }

  const VFS_OPERATION_ID vfsOperation = ToVfsOperation(operation);
  VFS_OPERATION_RESULT vfsResult{};
  vfsResult.size = sizeof(vfsResult);
  vfsResult.version = KODI_VFS_OPERATIONS_ABI_VERSION;
  vfsResult.operation = vfsOperation;

  const auto callResult = m_table->read_operation(
      m_instance, context, static_cast<uint8_t*>(buffer), bufferSize, &vfsOperation, &vfsResult);
  if (callResult != VFS_OPERATION_CALL_OK || !IsResultValid(vfsResult, vfsOperation))
  {
    SetOperationResult(result, operation,
                       {XFILE::FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE,
                        static_cast<int>(callResult), 0});
    return -1;
  }

  SetOperationResult(result, operation, ToFileStatus(vfsResult));
  if (result.status.code == XFILE::FileOperationStatusCode::SUCCESS)
  {
    if (vfsResult.value < 0 || static_cast<uint64_t>(vfsResult.value) > bufferSize)
    {
      result.status.code = XFILE::FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE;
      return -1;
    }
    return static_cast<ssize_t>(vfsResult.value);
  }
  return result.status.code == XFILE::FileOperationStatusCode::END_OF_INPUT ? 0 : -1;
}

int64_t ADDON::CVFSOperationExtension::Seek(
    VFS_FILE_HANDLE context,
    int64_t position,
    int whence,
    const XFILE::SourceOperationIdentity& operation,
    XFILE::FileOperationResult& result) const
{
  if (!IsPhysicalOperation(operation.kind))
  {
    SetOperationResult(result, operation,
                       {XFILE::FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE, 0, 0});
    return -1;
  }

  const VFS_OPERATION_ID vfsOperation = ToVfsOperation(operation);
  VFS_OPERATION_RESULT vfsResult{};
  vfsResult.size = sizeof(vfsResult);
  vfsResult.version = KODI_VFS_OPERATIONS_ABI_VERSION;
  vfsResult.operation = vfsOperation;
  if (!HasField(m_table, offsetof(KodiToAddonFuncTable_VFSOperations_V1, seek_operation),
                sizeof(m_table->seek_operation)) ||
      !m_table->seek_operation)
  {
    SetOperationResult(result, operation,
                       {XFILE::FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE, 0, 0});
    return -1;
  }

  const auto callResult = m_table->seek_operation(
      m_instance, context, position, whence, &vfsOperation, &vfsResult);
  if (callResult != VFS_OPERATION_CALL_OK || !IsResultValid(vfsResult, vfsOperation))
  {
    SetOperationResult(result, operation,
                       {XFILE::FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE,
                        static_cast<int>(callResult), 0});
    return -1;
  }

  SetOperationResult(result, operation, ToFileStatus(vfsResult));
  return result.status.code == XFILE::FileOperationStatusCode::SUCCESS ? vfsResult.value : -1;
}

VFS_OPERATION_CANCEL_RESULT ADDON::CVFSOperationExtension::Cancel(
    VFS_FILE_HANDLE context,
    const XFILE::SourceOperationIdentity& operation) const
{
  if (!m_selected || !IsPhysicalOperation(operation.kind) ||
      (m_capabilities.flags & VFS_CAP_CANCEL_REQUEST_SUPPORTED) == 0 ||
      !HasField(m_table, offsetof(KodiToAddonFuncTable_VFSOperations_V1, request_cancel),
                sizeof(m_table->request_cancel)) ||
      !m_table->request_cancel)
    return VFS_CANCEL_INVALID;

  const VFS_OPERATION_ID vfsOperation = ToVfsOperation(operation);
  return m_table->request_cancel(m_instance, context, &vfsOperation);
}

CVFSEntry::ProtocolInfo::ProtocolInfo(const AddonInfoPtr& addonInfo)
  : supportPath(addonInfo->Type(AddonType::VFS)->GetValue("@supportPath").asBoolean()),
    supportUsername(addonInfo->Type(AddonType::VFS)->GetValue("@supportUsername").asBoolean()),
    supportPassword(addonInfo->Type(AddonType::VFS)->GetValue("@supportPassword").asBoolean()),
    supportPort(addonInfo->Type(AddonType::VFS)->GetValue("@supportPort").asBoolean()),
    supportBrowsing(addonInfo->Type(AddonType::VFS)->GetValue("@supportBrowsing").asBoolean()),
    supportWrite(addonInfo->Type(AddonType::VFS)->GetValue("@supportWrite").asBoolean()),
    defaultPort(addonInfo->Type(AddonType::VFS)->GetValue("@defaultPort").asInteger()),
    type(addonInfo->Type(AddonType::VFS)->GetValue("@protocols").asString()),
    label(addonInfo->Type(AddonType::VFS)->GetValue("@label").asInteger())
{
}

CVFSEntry::CVFSEntry(const AddonInfoPtr& addonInfo)
  : IAddonInstanceHandler(ADDON_INSTANCE_VFS, addonInfo),
    m_protocols(addonInfo->Type(AddonType::VFS)->GetValue("@protocols").asString()),
    m_extensions(addonInfo->Type(AddonType::VFS)->GetValue("@extensions").asString()),
    m_zeroconf(addonInfo->Type(AddonType::VFS)->GetValue("@zeroconf").asString()),
    m_files(addonInfo->Type(AddonType::VFS)->GetValue("@files").asBoolean()),
    m_directories(addonInfo->Type(AddonType::VFS)->GetValue("@directories").asBoolean()),
    m_filedirectories(addonInfo->Type(AddonType::VFS)->GetValue("@filedirectories").asBoolean()),
    m_protocolInfo(addonInfo)
{
  if (!addonInfo->Type(AddonType::VFS)->GetValue("@supportDialog").asBoolean())
    m_protocolInfo.type.clear();

  // Create "C" interface structures, used as own parts to prevent API problems on update
  m_ifc.vfs = new AddonInstance_VFSEntry;
  m_ifc.vfs->props = new AddonProps_VFSEntry();
  m_ifc.vfs->toAddon = new KodiToAddonFuncTable_VFSEntry();
  m_ifc.vfs->toKodi = new AddonToKodiFuncTable_VFSEntry();

  m_ifc.vfs->toKodi->kodiInstance = this;
  if (CreateInstance() != ADDON_STATUS_OK)
    CLog::Log(LOGFATAL, "CVFSEntry - Couldn't create instance on add-on '{}'", addonInfo->Name());

  m_operationExtension = CVFSOperationExtension(
      Addon()->GetVFSOperations(KODI_VFS_OPERATIONS_ABI_VERSION), m_ifc.vfs);
}

CVFSEntry::~CVFSEntry()
{
  DestroyInstance();

  // Delete "C" interface structures
  delete m_ifc.vfs->toAddon;
  delete m_ifc.vfs->toKodi;
  delete m_ifc.vfs->props;
  delete m_ifc.vfs;
}

void* CVFSEntry::Open(const CURL& url)
{
  if (!m_ifc.vfs->toAddon->open)
    return nullptr;

  CVFSURLWrapper url2(url);
  return m_ifc.vfs->toAddon->open(m_ifc.vfs, &url2.GetURL());
}

void* CVFSEntry::OpenForWrite(const CURL& url, bool bOverWrite)
{
  if (!m_ifc.vfs->toAddon->open_for_write)
    return nullptr;

  CVFSURLWrapper url2(url);
  return m_ifc.vfs->toAddon->open_for_write(m_ifc.vfs, &url2.GetURL(), bOverWrite);
}

bool CVFSEntry::Exists(const CURL& url) const
{
  if (!m_ifc.vfs->toAddon->exists)
    return false;

  CVFSURLWrapper url2(url);
  return m_ifc.vfs->toAddon->exists(m_ifc.vfs, &url2.GetURL());
}

int CVFSEntry::Stat(const CURL& url, struct __stat64* buffer) const
{
  int ret = -1;
  if (!m_ifc.vfs->toAddon->stat)
    return ret;

  CVFSURLWrapper url2(url);
  STAT_STRUCTURE statBuffer = {};
  ret = m_ifc.vfs->toAddon->stat(m_ifc.vfs, &url2.GetURL(), &statBuffer);

  *buffer = {};
  buffer->st_dev = statBuffer.deviceId;
  buffer->st_ino = statBuffer.fileSerialNumber;
  buffer->st_size = statBuffer.size;
  buffer->st_atime = statBuffer.accessTime;
  buffer->st_mtime = statBuffer.modificationTime;
  buffer->st_ctime = statBuffer.statusTime;
  buffer->st_mode = 0;
  if (statBuffer.isDirectory)
    buffer->st_mode |= S_IFDIR;
  if (statBuffer.isSymLink)
    buffer->st_mode |= S_IFLNK;
  if (statBuffer.isBlock)
    buffer->st_mode |= S_IFBLK;
  if (statBuffer.isCharacter)
    buffer->st_mode |= S_IFCHR;
  if (statBuffer.isFifo)
    buffer->st_mode |= S_IFIFO;
  if (statBuffer.isRegular)
    buffer->st_mode |= S_IFREG;
  if (statBuffer.isSocket)
    buffer->st_mode |= S_IFSOCK;

  return ret;
}

ssize_t CVFSEntry::Read(void* ctx, void* lpBuf, size_t uiBufSize) const
{
  if (!m_ifc.vfs->toAddon->read)
    return 0;

  return m_ifc.vfs->toAddon->read(m_ifc.vfs, ctx, static_cast<uint8_t*>(lpBuf), uiBufSize);
}

ssize_t CVFSEntry::Write(void* ctx, const void* lpBuf, size_t uiBufSize) const
{
  if (!m_ifc.vfs->toAddon->write)
    return 0;

  return m_ifc.vfs->toAddon->write(m_ifc.vfs, ctx, static_cast<const uint8_t*>(lpBuf), uiBufSize);
}

int64_t CVFSEntry::Seek(void* ctx, int64_t position, int whence) const
{
  if (!m_ifc.vfs->toAddon->seek)
    return 0;

  return m_ifc.vfs->toAddon->seek(m_ifc.vfs, ctx, position, whence);
}

int CVFSEntry::Truncate(void* ctx, int64_t size) const
{
  if (!m_ifc.vfs->toAddon->truncate)
    return 0;

  return m_ifc.vfs->toAddon->truncate(m_ifc.vfs, ctx, size);
}

void CVFSEntry::Close(void* ctx) const
{
  if (m_ifc.vfs->toAddon->close)
    m_ifc.vfs->toAddon->close(m_ifc.vfs, ctx);
}

int64_t CVFSEntry::GetPosition(void* ctx) const
{
  if (!m_ifc.vfs->toAddon->get_position)
    return 0;

  return m_ifc.vfs->toAddon->get_position(m_ifc.vfs, ctx);
}

int CVFSEntry::GetChunkSize(void* ctx) const
{
  if (!m_ifc.vfs->toAddon->get_chunk_size)
    return 0;

  return m_ifc.vfs->toAddon->get_chunk_size(m_ifc.vfs, ctx);
}

int64_t CVFSEntry::GetLength(void* ctx) const
{
  if (!m_ifc.vfs->toAddon->get_length)
    return 0;

  return m_ifc.vfs->toAddon->get_length(m_ifc.vfs, ctx);
}

int CVFSEntry::IoControl(void* ctx, XFILE::IOControl request, void* param) const
{
  switch (request)
  {
    case XFILE::IOControl::SEEK_POSSIBLE:
    {
      if (!m_ifc.vfs->toAddon->io_control_get_seek_possible)
        return -1;
      return m_ifc.vfs->toAddon->io_control_get_seek_possible(m_ifc.vfs, ctx) ? 1 : 0;
    }
    case XFILE::IOControl::CACHE_STATUS:
    {
      if (!m_ifc.vfs->toAddon->io_control_get_cache_status)
        return -1;

      auto* kodiData = static_cast<XFILE::SCacheStatus*>(param);
      if (!kodiData)
        return -1;

      VFS_CACHE_STATUS_DATA status;
      int ret = m_ifc.vfs->toAddon->io_control_get_cache_status(m_ifc.vfs, ctx, &status) ? 0 : -1;
      if (ret >= 0)
      {
        kodiData->forward = status.forward;
        kodiData->maxrate = status.maxrate;
        kodiData->currate = status.currate;
        kodiData->lowrate = status.lowrate;
      }
      return ret;
    }
    case XFILE::IOControl::CACHE_SETRATE:
    {
      if (!m_ifc.vfs->toAddon->io_control_set_cache_rate)
        return -1;

      const uint32_t& iParam = *static_cast<uint32_t*>(param);
      return m_ifc.vfs->toAddon->io_control_set_cache_rate(m_ifc.vfs, ctx, iParam) ? 1 : 0;
    }
    case XFILE::IOControl::SET_RETRY:
    {
      if (!m_ifc.vfs->toAddon->io_control_set_retry)
        return -1;

      const bool& bParam = *static_cast<bool*>(param);
      return m_ifc.vfs->toAddon->io_control_set_retry(m_ifc.vfs, ctx, bParam) ? 0 : -1;
    }

    // Not by addon supported io's
    case XFILE::IOControl::SET_CACHE:
    case XFILE::IOControl::NATIVE:
    default:
      break;
  }

  return -1;
}

bool CVFSEntry::Delete(const CURL& url) const
{
  if (!m_ifc.vfs->toAddon->delete_it)
    return false;

  CVFSURLWrapper url2(url);
  return m_ifc.vfs->toAddon->delete_it(m_ifc.vfs, &url2.GetURL());
}

bool CVFSEntry::Rename(const CURL& url, const CURL& url2) const
{
  if (!m_ifc.vfs->toAddon->rename)
    return false;

  CVFSURLWrapper url3(url);
  CVFSURLWrapper url4(url2);
  return m_ifc.vfs->toAddon->rename(m_ifc.vfs, &url3.GetURL(), &url4.GetURL());
}

void CVFSEntry::ClearOutIdle() const
{
  if (m_ifc.vfs->toAddon->clear_out_idle)
    m_ifc.vfs->toAddon->clear_out_idle(m_ifc.vfs);
}

void CVFSEntry::DisconnectAll() const
{
  if (m_ifc.vfs->toAddon->disconnect_all)
    m_ifc.vfs->toAddon->disconnect_all(m_ifc.vfs);
}

bool CVFSEntry::DirectoryExists(const CURL& url) const
{
  if (!m_ifc.vfs->toAddon->directory_exists)
    return false;

  CVFSURLWrapper url2(url);
  return m_ifc.vfs->toAddon->directory_exists(m_ifc.vfs, &url2.GetURL());
}

bool CVFSEntry::RemoveDirectory(const CURL& url) const
{
  if (!m_ifc.vfs->toAddon->remove_directory)
    return false;

  CVFSURLWrapper url2(url);
  return m_ifc.vfs->toAddon->remove_directory(m_ifc.vfs, &url2.GetURL());
}

bool CVFSEntry::CreateDirectory(const CURL& url) const
{
  if (!m_ifc.vfs->toAddon->create_directory)
    return false;

  CVFSURLWrapper url2(url);
  return m_ifc.vfs->toAddon->create_directory(m_ifc.vfs, &url2.GetURL());
}

namespace
{
void VFSDirEntriesToCFileItemList(int num_entries, const VFSDirEntry* entries, CFileItemList& items)
{
  for (int i=0;i<num_entries;++i)
  {
    auto item = std::make_shared<CFileItem>();
    item->SetLabel(entries[i].label);
    item->SetPath(URIUtils::SanitiseUrlEncoding(entries[i].path));
    item->SetSize(entries[i].size);
    item->SetDateTime(entries[i].date_time);
    item->SetFolder(entries[i].folder);
    if (entries[i].title)
      item->SetTitle(entries[i].title);
    for (unsigned int j=0;j<entries[i].num_props;++j)
    {
      if (StringUtils::CompareNoCase(entries[i].properties[j].name, "propmisusepreformatted") == 0)
      {
        if (StringUtils::CompareNoCase(entries[i].properties[j].name, "true") == 0)
          item->SetLabelPreformatted(true);
        else
          item->SetLabelPreformatted(false);
      } else
        item->SetProperty(entries[i].properties[j].name,
                          entries[i].properties[j].val);
    }
    items.Add(std::move(item));
  }
}
} // unnamed namespace

bool CVFSEntry::GetDirectory(const CURL& url, CFileItemList& items, void* ctx) const
{
  if (!m_ifc.vfs->toAddon->get_directory || !m_ifc.vfs->toAddon->free_directory)
    return false;

  VFSGetDirectoryCallbacks callbacks;
  callbacks.ctx = ctx;
  callbacks.get_keyboard_input = CVFSEntryIDirectoryWrapper::DoGetKeyboardInput;
  callbacks.set_error_dialog = CVFSEntryIDirectoryWrapper::DoSetErrorDialog;
  callbacks.require_authentication = CVFSEntryIDirectoryWrapper::DoRequireAuthentication;

  VFSDirEntry* entries = nullptr;
  int num_entries = 0;
  CVFSURLWrapper url2(url);
  bool ret = m_ifc.vfs->toAddon->get_directory(m_ifc.vfs, &url2.GetURL(), &entries, &num_entries,
                                               &callbacks);
  if (ret)
  {
    VFSDirEntriesToCFileItemList(num_entries, entries, items);
    m_ifc.vfs->toAddon->free_directory(m_ifc.vfs, entries, num_entries);
  }

  return ret;
}

bool CVFSEntry::ContainsFiles(const CURL& url, CFileItemList& items) const
{
  if (!m_ifc.vfs->toAddon->contains_files || !m_ifc.vfs->toAddon->free_directory)
    return false;

  VFSDirEntry* entries = nullptr;
  int num_entries = 0;

  CVFSURLWrapper url2(url);
  char rootpath[ADDON_STANDARD_STRING_LENGTH];
  rootpath[0] = 0;
  bool ret = m_ifc.vfs->toAddon->contains_files(m_ifc.vfs, &url2.GetURL(), &entries, &num_entries,
                                                rootpath);
  if (!ret)
    return false;

  VFSDirEntriesToCFileItemList(num_entries, entries, items);
  m_ifc.vfs->toAddon->free_directory(m_ifc.vfs, entries, num_entries);
  if (strlen(rootpath))
    items.SetPath(URIUtils::SanitiseUrlEncoding(rootpath));

  return true;
}

bool CVFSEntry::Open(const CURL& url,
                     const XFILE::SourceOperationIdentity& operation,
                     XFILE::FileOperationResult& result,
                     VFS_FILE_HANDLE& context) const
{
  if (!m_operationExtension.IsSelected())
    return false;
  return m_operationExtension.Open(url, operation, result, context);
}

ssize_t CVFSEntry::Read(VFS_FILE_HANDLE context,
                        void* buffer,
                        size_t bufferSize,
                        const XFILE::SourceOperationIdentity& operation,
                        XFILE::FileOperationResult& result) const
{
  if (!m_operationExtension.IsSelected())
    return -1;
  return m_operationExtension.Read(context, buffer, bufferSize, operation, result);
}

int64_t CVFSEntry::Seek(VFS_FILE_HANDLE context,
                        int64_t position,
                        int whence,
                        const XFILE::SourceOperationIdentity& operation,
                        XFILE::FileOperationResult& result) const
{
  if (!m_operationExtension.IsSelected())
    return -1;
  return m_operationExtension.Seek(context, position, whence, operation, result);
}

VFS_OPERATION_CANCEL_RESULT CVFSEntry::RequestCancel(
    VFS_FILE_HANDLE context,
    const XFILE::SourceOperationIdentity& operation) const
{
  if (!m_operationExtension.IsSelected())
    return VFS_CANCEL_INVALID;
  return m_operationExtension.Cancel(context, operation);
}

CVFSEntryIFileWrapper::CVFSEntryIFileWrapper(VFSEntryPtr ptr) : m_addon(std::move(ptr))
{
}

CVFSEntryIFileWrapper::~CVFSEntryIFileWrapper()
{
  Close();
}

bool CVFSEntryIFileWrapper::Open(const CURL& url)
{
  return m_operationLifetime.SetContext(m_addon->Open(url)) != nullptr;
}

bool CVFSEntryIFileWrapper::Open(const CURL& url,
                                 const XFILE::SourceOperationIdentity& operation,
                                 XFILE::FileOperationResult& result)
{
  if (!m_addon->HasOperationExtension())
    return IFile::Open(url, operation, result);

  if (!BeginOperation(operation))
  {
    SetOperationResult(result, operation,
                       {XFILE::FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE, 0, 0});
    return false;
  }

  VFS_FILE_HANDLE context = nullptr;
  const bool opened = m_addon->Open(url, operation, result, context);
  if (opened)
    m_operationLifetime.SetContext(context);
  EndOperation(operation);
  return opened;
}

bool CVFSEntryIFileWrapper::OpenForWrite(const CURL& url, bool bOverWrite)
{
  return m_operationLifetime.SetContext(m_addon->OpenForWrite(url, bOverWrite)) != nullptr;
}

bool CVFSEntryIFileWrapper::Exists(const CURL& url)
{
  return m_addon->Exists(url);
}

int CVFSEntryIFileWrapper::Stat(const CURL& url, struct __stat64* buffer)
{
  return m_addon->Stat(url, buffer);
}

int CVFSEntryIFileWrapper::Truncate(int64_t size)
{
  return m_addon->Truncate(m_operationLifetime.GetContext(), size);
}

ssize_t CVFSEntryIFileWrapper::Read(void* lpBuf, size_t uiBufSize)
{
  const auto context = m_operationLifetime.GetContext();
  if (!context)
    return 0;

  return m_addon->Read(context, lpBuf, uiBufSize);
}

ssize_t CVFSEntryIFileWrapper::Read(void* lpBuf,
                                    size_t uiBufSize,
                                    const XFILE::SourceOperationIdentity& operation,
                                    XFILE::FileOperationResult& result)
{
  if (!m_addon->HasOperationExtension())
    return IFile::Read(lpBuf, uiBufSize, operation, result);

  VFS_FILE_HANDLE context;
  if (!BeginOperation(operation, context))
  {
    SetOperationResult(result, operation,
                       {XFILE::FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE, 0, 0});
    return -1;
  }

  const ssize_t bytes = m_addon->Read(context, lpBuf, uiBufSize, operation, result);
  EndOperation(operation);
  return bytes;
}

ssize_t CVFSEntryIFileWrapper::Write(const void* lpBuf, size_t uiBufSize)
{
  const auto context = m_operationLifetime.GetContext();
  if (!context)
    return 0;

  return m_addon->Write(context, lpBuf, uiBufSize);
}

int64_t CVFSEntryIFileWrapper::Seek(int64_t iFilePosition, int whence)
{
  const auto context = m_operationLifetime.GetContext();
  if (!context)
    return 0;

  return m_addon->Seek(context, iFilePosition, whence);
}

int64_t CVFSEntryIFileWrapper::Seek(
    int64_t iFilePosition,
    int whence,
    const XFILE::SourceOperationIdentity& operation,
    XFILE::FileOperationResult& result)
{
  if (!m_addon->HasOperationExtension())
    return IFile::Seek(iFilePosition, whence, operation, result);

  VFS_FILE_HANDLE context;
  if (!BeginOperation(operation, context))
  {
    SetOperationResult(result, operation,
                       {XFILE::FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE, 0, 0});
    return -1;
  }

  const int64_t position = m_addon->Seek(
      context, iFilePosition, whence, operation, result);
  EndOperation(operation);
  return position;
}

void CVFSEntryIFileWrapper::Close()
{
  VFS_FILE_HANDLE context = m_operationLifetime.TakeContext();
  if (context)
    m_addon->Close(context);
}

void CVFSEntryIFileWrapper::SetTransportCancellation(
    const std::shared_ptr<XFILE::CTransportCancellation>& cancellation)
{
  // The operation ABI uses the exact active operation identity for cancellation.
  // The legacy transport cancellation object is intentionally not exposed over
  // the addon ABI.
  static_cast<void>(cancellation);
}

void CVFSEntryIFileWrapper::RequestCancel()
{
  XFILE::SourceOperationIdentity operation;
  VFS_FILE_HANDLE context = nullptr;
  auto cancellation = m_operationLifetime.AcquireCancellation(operation, context);
  if (!cancellation)
    return;

  m_addon->RequestCancel(context, operation);
}

bool CVFSEntryIFileWrapper::BeginOperation(const XFILE::SourceOperationIdentity& operation)
{
  return m_operationLifetime.BeginOpen(operation);
}

bool CVFSEntryIFileWrapper::BeginOperation(
    const XFILE::SourceOperationIdentity& operation,
    VFS_FILE_HANDLE& context)
{
  return m_operationLifetime.BeginFileOperation(operation, context);
}

void CVFSEntryIFileWrapper::EndOperation(
    const XFILE::SourceOperationIdentity& operation)
{
  m_operationLifetime.End(operation);
}

int64_t CVFSEntryIFileWrapper::GetPosition()
{
  const auto context = m_operationLifetime.GetContext();
  if (!context)
    return 0;

  return m_addon->GetPosition(context);
}

int CVFSEntryIFileWrapper::GetChunkSize()
{
  const auto context = m_operationLifetime.GetContext();
  if (!context)
    return 0;

  return m_addon->GetChunkSize(context);
}

int64_t CVFSEntryIFileWrapper::GetLength()
{
  const auto context = m_operationLifetime.GetContext();
  if (!context)
    return 0;

  return m_addon->GetLength(context);
}

int CVFSEntryIFileWrapper::IoControl(XFILE::IOControl request, void* param)
{
  const auto context = m_operationLifetime.GetContext();
  if (!context)
    return 0;

  return m_addon->IoControl(context, request, param);
}

bool CVFSEntryIFileWrapper::Delete(const CURL& url)
{
  return m_addon->Delete(url);
}

bool CVFSEntryIFileWrapper::Rename(const CURL& url, const CURL& url2)
{
  return m_addon->Rename(url, url2);
}

CVFSEntryIDirectoryWrapper::CVFSEntryIDirectoryWrapper(VFSEntryPtr ptr) : m_addon(std::move(ptr))
{
}

bool CVFSEntryIDirectoryWrapper::Exists(const CURL& url)
{
  return m_addon->DirectoryExists(url);
}

bool CVFSEntryIDirectoryWrapper::Remove(const CURL& url)
{
  return m_addon->RemoveDirectory(url);
}

bool CVFSEntryIDirectoryWrapper::Create(const CURL& url)
{
  return m_addon->CreateDirectory(url);
}

bool CVFSEntryIDirectoryWrapper::GetDirectory(const CURL& url,
                                              CFileItemList& items)
{
  return m_addon->GetDirectory(url, items, this);
}

bool CVFSEntryIDirectoryWrapper::DoGetKeyboardInput(void* ctx,
                                                    const char* heading,
                                                    char** input,
                                                    bool hidden_input)
{
  return static_cast<CVFSEntryIDirectoryWrapper*>(ctx)->GetKeyboardInput2(heading, input, hidden_input);
}

bool CVFSEntryIDirectoryWrapper::GetKeyboardInput2(const char* heading,
                                                   char** input,
                                                   bool hidden_input)
{
  std::string inp;
  bool result;
  if ((result=GetKeyboardInput(CVariant(std::string(heading)), inp, hidden_input)))
    *input = strdup(inp.c_str());

  return result;
}

void CVFSEntryIDirectoryWrapper::DoSetErrorDialog(void* ctx, const char* heading,
                                                  const char* line1,
                                                  const char* line2,
                                                  const char* line3)
{
  static_cast<CVFSEntryIDirectoryWrapper*>(ctx)->SetErrorDialog2(heading, line1,
                                                                 line2, line3);
}

void CVFSEntryIDirectoryWrapper::SetErrorDialog2(const char* heading,
                                                 const char* line1,
                                                 const char* line2,
                                                 const char* line3)
{
  CVariant l2{0};
  CVariant l3{0};
  if (line2)
    l2 = std::string(line2);
  if (line3)
    l3 = std::string(line3);
  if (m_flags & XFILE::DIR_FLAG_ALLOW_PROMPT)
    SetErrorDialog(CVariant(std::string(heading)),
                   CVariant(std::string(line1)), l2, l3);
}

void CVFSEntryIDirectoryWrapper::DoRequireAuthentication(void* ctx,
                                                         const char* url)
{
  static_cast<CVFSEntryIDirectoryWrapper*>(ctx)->RequireAuthentication2(CURL(url));
}

void CVFSEntryIDirectoryWrapper::RequireAuthentication2(const CURL& url)
{
  if (m_flags & XFILE::DIR_FLAG_ALLOW_PROMPT)
    RequireAuthentication(url);
}

} /*namespace ADDON*/
