/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUILargeTextureManager.h"

#include "ServiceBroker.h"
#include "TextureCache.h"
#include "application/AppInboundProtocol.h"
#include "commons/ilog.h"
#include "guilib/GUIComponent.h"
#include "guilib/Texture.h"
#include "jobs/JobManager.h"
#include "rendering/RenderSystem.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/TimeUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <mutex>

CImageLoader::CImageLoader(const std::string& path,
                           unsigned int targetWidth,
                           unsigned int targetHeight,
                           CAspectRatio::AspectRatio aspectRatio,
                           const bool useCache,
                           bool allowRecovery)
  : m_path(path),
    m_texture(nullptr),
    m_allowRecovery(allowRecovery),
    m_targetWidth(targetWidth),
    m_targetHeight(targetHeight),
    m_aspectRatio(aspectRatio)
{
  m_use_cache = useCache;
}

CImageLoader::~CImageLoader() = default;

bool CImageLoader::DoWork()
{
  bool needsChecking = false;
  std::string loadPath;

  std::string texturePath = CServiceBroker::GetGUI()->GetTextureManager().GetTexturePath(m_path);
  if (texturePath.empty())
    return false;

  if (m_use_cache)
    loadPath = CServiceBroker::GetTextureCache()->CheckCachedImage(texturePath, needsChecking);
  else
    loadPath = texturePath;

  if (!loadPath.empty())
  {
    // direct route - load the image
    auto start = std::chrono::steady_clock::now();
#if defined(KODI_VULKAN_QUALIFICATION_BUILD)
    const char* recoveryProbe = std::getenv("KODI_ARTWORK_RECOVERY_PROBE");
    const bool diagnostic = recoveryProbe && std::strcmp(recoveryProbe, "1") == 0;
#else
    constexpr bool diagnostic = false;
#endif
    const char* encodedOwnership = std::getenv("KODI_ARTWORK_ENCODED_OWNERSHIP");
    const char* singleDecode = std::getenv("KODI_ARTWORK_SINGLE_DECODE");
    const bool retainWithoutProbe = (!encodedOwnership || std::strcmp(encodedOwnership, "1") == 0) &&
                                    (!singleDecode || std::strcmp(singleDecode, "1") == 0);
    const bool qualifyRecovery = m_allowRecovery && (diagnostic || retainWithoutProbe) &&
                                 CServiceBroker::GetRenderSystem()->RequiresTextureSourceRetention();
    m_texture = CTexture::LoadFromFile(loadPath, m_targetWidth, m_targetHeight, m_aspectRatio,
                                       "", qualifyRecovery);

    auto end = std::chrono::steady_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);

    if (duration.count() > 100)
      CLog::Log(LOGDEBUG, "{} - took {} ms to load {}", __FUNCTION__, duration.count(), loadPath);

    if (m_texture)
    {
      if (needsChecking)
        CServiceBroker::GetTextureCache()->BackgroundCacheImage(texturePath);

      if (CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_guiAsyncTextureUpload)
        m_texture->LoadToGPUAsync();

      if (CServiceBroker::GetRenderSystem()->RequiresTextureSourceRetention())
        (void)m_texture->PublishImmutablePixels();

      return true;
    }

    // Fallthrough on failure:
    CLog::Log(LOGERROR, "{} - Direct texture file loading failed for {}", __FUNCTION__, loadPath);
  }

  if (!m_use_cache)
    return false; // We're done

  // not in our texture cache or it failed to load from it, so try and load directly and then cache the result
  CServiceBroker::GetTextureCache()->CacheImage(texturePath, &m_texture, nullptr, m_targetWidth,
                                                m_targetHeight, m_aspectRatio);

  if (!m_texture)
    return false;

  if (CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_guiAsyncTextureUpload)
    m_texture->LoadToGPUAsync();

  if (CServiceBroker::GetRenderSystem()->RequiresTextureSourceRetention())
    (void)m_texture->PublishImmutablePixels();

  return true;
}

CGUILargeTextureManager::CLargeTexture::CLargeTexture(const std::string& path,
                                                      unsigned int targetWidth,
                                                      unsigned int targetHeight,
                                                      CAspectRatio::AspectRatio aspectRatio)
  : m_path(path),
    m_targetWidth(targetWidth),
    m_targetHeight(targetHeight),
    m_aspectRatio(aspectRatio)
{
  m_refCount = 1;
  m_timeToDelete = 0;
}

CGUILargeTextureManager::CLargeTexture::~CLargeTexture()
{
  assert(m_refCount == 0);
  m_texture.Free();
}

void CGUILargeTextureManager::CLargeTexture::AddRef()
{
  m_refCount++;
}

bool CGUILargeTextureManager::CLargeTexture::DecrRef(bool deleteImmediately)
{
  assert(m_refCount);
  m_refCount--;
  if (m_refCount == 0)
  {
    if (deleteImmediately)
      delete this;
    else
      m_timeToDelete = CTimeUtils::GetFrameTime() + TIME_TO_DELETE;
    return true;
  }
  return false;
}

bool CGUILargeTextureManager::CLargeTexture::DeleteIfRequired(bool deleteImmediately)
{
  if (m_refCount == 0 && (deleteImmediately || m_timeToDelete < CTimeUtils::GetFrameTime()))
  {
    delete this;
    return true;
  }
  return false;
}

void CGUILargeTextureManager::CLargeTexture::SetTexture(std::unique_ptr<CTexture> texture)
{
  assert(!m_texture.size());
  if (texture)
  {
    const auto width = texture->GetWidth();
    const auto height = texture->GetHeight();
    m_texture.Set(std::move(texture), width, height);
  }
}

bool CGUILargeTextureManager::CLargeTexture::NeedsArtworkReload() const
{
  return std::ranges::any_of(m_texture.m_textures, [](const auto& texture) {
    return texture && texture->NeedsArtworkReload();
  });
}

void CGUILargeTextureManager::CLargeTexture::DiscardFailedArtwork()
{
  assert(NeedsArtworkReload());
  // Clients retain shared ownership until they observe the replacement.
  m_texture.Reset();
}

CGUILargeTextureManager::CGUILargeTextureManager() = default;

CGUILargeTextureManager::~CGUILargeTextureManager() = default;

void CGUILargeTextureManager::CleanupUnusedImages(bool immediately)
{
  std::unique_lock lock(m_listSection);
  // check for items to remove from allocated list, and remove
  listIterator it = m_allocated.begin();
  while (it != m_allocated.end())
  {
    CLargeTexture *image = *it;
    if (image->DeleteIfRequired(immediately))
      it = m_allocated.erase(it);
    else
      ++it;
  }
}

// if available, increment reference count, and return the image.
// else, add to the queue list if appropriate.
bool CGUILargeTextureManager::GetImage(const std::string& path,
                                       CTextureArray& texture,
                                       unsigned int width,
                                       unsigned int height,
                                       CAspectRatio::AspectRatio aspectRatio,
                                       bool firstRequest,
                                       const bool useCache)
{
  std::unique_lock lock(m_listSection);
  for (listIterator it = m_allocated.begin(); it != m_allocated.end(); ++it)
  {
    CLargeTexture *image = *it;
    if (image->GetPath() == path && image->GetTargetWidth() == width &&
        image->GetTargetHeight() == height && image->GetAspectRatio() == aspectRatio)
    {
      if (firstRequest)
        image->AddRef();
      if (image->NeedsArtworkReload())
      {
        // Preserve the entry and its existing reference count. One new load
        // serves all clients; this replacement cannot retire decoded storage.
        auto manager = CServiceBroker::GetJobManager();
        auto loader = std::make_unique<CImageLoader>(path, width, height, aspectRatio,
                                                      useCache, false);
        if (!manager)
        {
          image->DiscardFailedArtwork();
          texture.Reset();
          return false;
        }
        m_queued.emplace_back(0, image);
        image->DiscardFailedArtwork();
        texture.Reset();
        const auto jobID = manager->AddJob(loader.release(), this, CJob::PRIORITY_NORMAL);
        if (!jobID)
        {
          m_queued.pop_back();
          return false;
        }
        m_queued.back().first = jobID;
        m_allocated.erase(it);
        CLog::Log(LOGINFO, "ARTWORK_RELOAD op=queued job={}", jobID);
        return true;
      }
      texture = image->GetTexture();
      return texture.size() > 0;
    }
  }

  if (firstRequest)
    QueueImage(path, width, height, aspectRatio, useCache);

  return true;
}

void CGUILargeTextureManager::ReleaseImage(const std::string& path,
                                           unsigned int width,
                                           unsigned int height,
                                           CAspectRatio::AspectRatio aspectRatio,
                                           bool immediately)
{
  std::unique_lock lock(m_listSection);
  for (listIterator it = m_allocated.begin(); it != m_allocated.end(); ++it)
  {
    CLargeTexture *image = *it;
    if (image->GetPath() == path && image->GetTargetWidth() == width &&
        image->GetTargetHeight() == height && image->GetAspectRatio() == aspectRatio)
    {
      if (image->DecrRef(immediately) && immediately)
        m_allocated.erase(it);
      return;
    }
  }
  for (queueIterator it = m_queued.begin(); it != m_queued.end(); ++it)
  {
    unsigned int id = it->first;
    CLargeTexture *image = it->second;
    if (image->GetPath() == path && image->GetTargetWidth() == width &&
        image->GetTargetHeight() == height && image->GetAspectRatio() == aspectRatio &&
        image->DecrRef(true))
    {
      // cancel this job
      CServiceBroker::GetJobManager()->CancelJob(id);
      m_queued.erase(it);
      return;
    }
  }
}

// queue the image, and start the background loader if necessary
void CGUILargeTextureManager::QueueImage(const std::string& path,
                                         unsigned int width,
                                         unsigned int height,
                                         CAspectRatio::AspectRatio aspectRatio,
                                         bool useCache)
{
  if (path.empty())
    return;

  std::unique_lock lock(m_listSection);
  for (queueIterator it = m_queued.begin(); it != m_queued.end(); ++it)
  {
    CLargeTexture *image = it->second;
    if (image->GetPath() == path && image->GetTargetWidth() == width &&
        image->GetTargetHeight() == height && image->GetAspectRatio() == aspectRatio)
    {
      image->AddRef();
      return; // already queued
    }
  }

  // queue the item
  CLargeTexture* image = new CLargeTexture(path, width, height, aspectRatio);
  unsigned int jobID = CServiceBroker::GetJobManager()->AddJob(
      new CImageLoader(path, width, height, aspectRatio, useCache), this, CJob::PRIORITY_NORMAL);
  m_queued.emplace_back(jobID, image);
}

void CGUILargeTextureManager::OnJobComplete(unsigned int jobID, bool success, CJob *job)
{
  // see if we still have this job id
  std::unique_lock lock(m_listSection);
  for (queueIterator it = m_queued.begin(); it != m_queued.end(); ++it)
  {
    if (it->first == jobID)
    { // found our job
      CImageLoader *loader = static_cast<CImageLoader*>(job);
      CLargeTexture *image = it->second;
      if (loader->IsRecoveryReplacement())
      {
        CLog::Log(LOGINFO, "ARTWORK_RELOAD op=publish job={} success={} instance={} recoverable={}",
                  jobID, bool(loader->m_texture),
                  loader->m_texture ? loader->m_texture->SourceInstanceIdentity().value : 0,
                  loader->m_texture && bool(loader->m_texture->AcquireEncodedArtworkRecovery()));
      }
      image->SetTexture(std::move(loader->m_texture));
      loader->m_texture = NULL; // we want to keep the texture, and jobs are auto-deleted.
      m_queued.erase(it);
      m_allocated.push_back(image);

      // Both a loaded image and a terminal load failure change what GetImage observes.
      // Publish the result before waking the owner, and do not notify under the list lock.
      lock.unlock();
      if (auto port = CServiceBroker::GetAppPort())
        port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
      return;
    }
  }
}
