/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Texture.h"

#include "DDSImage.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "commons/ilog.h"
#include "filesystem/File.h"
#include "filesystem/ResourceFile.h"
#include "filesystem/XbtFile.h"
#include "guilib/TextureBase.h"
#include "guilib/TextureFormats.h"
#include "guilib/iimage.h"
#include "guilib/FFmpegImage.h"
#include "guilib/imagefactory.h"
#include "messaging/ApplicationMessenger.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "windowing/WinSystem.h"
#if defined(TARGET_DARWIN_EMBEDDED)
#include <ImageIO/ImageIO.h>
#include "filesystem/File.h"
#endif
#if defined(TARGET_ANDROID)
#include "platform/android/filesystem/AndroidAppFile.h"
#endif
#include "rendering/RenderSystem.h"
#include "utils/MemUtils.h"

#include <algorithm>
#include <openssl/sha.h>
#include <stdexcept>
#include <cstring>
#include <exception>
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <vector>
#include <utility>

#include <atomic>

namespace
{
std::atomic_uint64_t g_nextTextureSourceInstanceIdentity{1};
// Experimental accounting: only encoded vector capacities, not allocator overhead.
constexpr size_t ENCODED_ARTWORK_BUDGET = 32 * 1024 * 1024;
std::mutex g_encodedArtworkMutex;
size_t g_encodedArtworkBytes{0};
size_t g_encodedArtworkCount{0};
uint64_t g_encodedArtworkDecodedBytes{0};
}

// Shared, generation-bound recovery lease. Decoded pixels remain authoritative.
struct EncodedArtworkRecovery
{
  const std::vector<uint8_t> bytes;
  const std::string mime;
  const unsigned int idealWidth;
  const unsigned int idealHeight;
  const CAspectRatio::AspectRatio aspect;
  const unsigned int decodeLimit;
  const bool supportsNPOT;
  const GUITextureSourceIdentity identity;
  const uint64_t contentRevision;
  const uint64_t decodedBytes;
  const std::array<uint8_t, 32> digest;
  bool accounted{false};

  ~EncodedArtworkRecovery() noexcept
  {
    if (!accounted)
      return;
    std::lock_guard lock(g_encodedArtworkMutex);
    g_encodedArtworkBytes -= bytes.capacity();
    --g_encodedArtworkCount;
    g_encodedArtworkDecodedBytes -= decodedBytes;
    try
    {
      CLog::Log(LOGINFO,
                "ARTWORK_ENCODED_OWNER op=release capacity={} decoded={} live={} count={} associated_decoded={}",
                bytes.capacity(), decodedBytes, g_encodedArtworkBytes, g_encodedArtworkCount,
                g_encodedArtworkDecodedBytes);
    }
    catch (...)
    {
      // Diagnostic logging must not interfere with destruction.
    }
  }
};

std::shared_ptr<const EncodedArtworkRecovery> CTexture::AcquireEncodedArtworkRecovery() const noexcept
{
  if (m_encodedArtworkRecovery && RecoveryContentRevision() != UINT64_MAX &&
      m_encodedArtworkRecovery->identity.instance == SourceInstanceIdentity() &&
      m_encodedArtworkRecovery->contentRevision == RecoveryContentRevision())
    return m_encodedArtworkRecovery;
  if (m_encodedArtworkRecovery)
  {
#if defined(KODI_VULKAN_QUALIFICATION_BUILD)
    try
    {
      const auto* enabled = std::getenv("KODI_ARTWORK_ASYNC_RECOVERY_PROBE");
      if (enabled && std::strcmp(enabled, "1") == 0)
        CLog::Log(LOGINFO,
                  "ARTWORK_ASYNC_ADMISSION reason=content_mismatch instance={} encoded_generation={} current_generation={} encoded_revision={} current_revision={}",
                  SourceIdentity().instance.value, m_encodedArtworkRecovery->identity.generation.value,
                  SourceIdentity().generation.value, m_encodedArtworkRecovery->contentRevision,
                  RecoveryContentRevision());
    }
    catch (...) {}
#endif
  }
  return {};
}

namespace
{
class CpuArtworkTexture final : public CTexture
{
public:
  CpuArtworkTexture() : CTexture(CpuOnlyConstruction{}) {}
  void CreateTextureObject() override {}
  void DestroyTextureObject() override {}
  void LoadToGPU() override {}
  void BindToUnit(unsigned int) override {}
};
}

std::unique_ptr<CTexture> CTexture::DecodeCpuArtwork(
    const uint8_t* bytes, size_t size, const std::string& mime,
    unsigned int idealWidth, unsigned int idealHeight,
    CAspectRatio::AspectRatio aspect, const CpuAllocationPolicy& policy)
{
  if (!bytes || size == 0 || size > 8 * 1024 * 1024 || policy.maxTextureSize == 0 ||
      (mime != "image/jpeg" && mime != "image/jpg" && mime != "image/png"))
    return {};
  auto recovered = std::make_unique<CpuArtworkTexture>();
  CFFmpegImage decoder(mime);
  // CFFmpegImage's memory AVIO is read-only: mem_file_read copies FROM this
  // buffer, and mem_file_seek changes only its cursor. IImage predates const input.
  if (!recovered->LoadIImage(&decoder, const_cast<uint8_t*>(bytes),
                             static_cast<unsigned int>(size), idealWidth, idealHeight,
                             aspect, &policy))
    return {};
  return recovered;
}

std::unique_ptr<CTexture> CTexture::RecoverEncodedArtwork(
    const std::shared_ptr<const EncodedArtworkRecovery>& owner)
{
  if (!owner)
    return {};
  auto recovered = DecodeCpuArtwork(owner->bytes.data(), owner->bytes.size(), owner->mime,
                                    owner->idealWidth, owner->idealHeight, owner->aspect,
                                    {owner->decodeLimit, owner->supportsNPOT});
  if (!recovered || static_cast<uint64_t>(recovered->GetPitch()) * recovered->GetRows() !=
                        owner->decodedBytes)
    return {};
  return recovered;
}

void CTexture::RetainQualifiedEncodedArtwork(std::vector<uint8_t> buf, const std::string& mime,
                                            unsigned int idealWidth, unsigned int idealHeight,
                                            CAspectRatio::AspectRatio aspect,
                                            const CpuAllocationPolicy& policy)
{
  const auto decodedBytes = static_cast<uint64_t>(GetPitch()) * GetRows();
  if (!GetPixelsReadOnly() || GetFormat() != XB_FMT_A8R8G8B8 ||
      decodedBytes == 0 || decodedBytes > 32 * 1024 * 1024 ||
      buf.empty() || buf.capacity() >= decodedBytes || buf.capacity() > 8 * 1024 * 1024)
    return;
  std::array<uint8_t, 32> digest{};
  if (!SHA256(GetPixelsReadOnly(), static_cast<size_t>(decodedBytes), digest.data()))
    return;
  // Declare the owner outside the lock scope: even an exception during
  // logging must not destroy an accounted owner under its accounting mutex.
  std::shared_ptr<EncodedArtworkRecovery> owner;
  try
  {
    std::lock_guard lock(g_encodedArtworkMutex);
    if (buf.capacity() <= ENCODED_ARTWORK_BUDGET - g_encodedArtworkBytes)
    {
      owner = std::shared_ptr<EncodedArtworkRecovery>(new EncodedArtworkRecovery{
          std::move(buf), mime, idealWidth, idealHeight, aspect, policy.maxTextureSize, policy.supportsNPOT,
          SourceIdentity(), RecoveryContentRevision(), decodedBytes, digest});
      g_encodedArtworkBytes += owner->bytes.capacity();
      ++g_encodedArtworkCount;
      g_encodedArtworkDecodedBytes += decodedBytes;
      owner->accounted = true;
      CLog::Log(LOGINFO,
                "ARTWORK_ENCODED_OWNER op=admit capacity={} decoded={} live={} count={} associated_decoded={}",
                owner->bytes.capacity(), decodedBytes, g_encodedArtworkBytes,
                g_encodedArtworkCount, g_encodedArtworkDecodedBytes);
    }
    else
    {
      CLog::Log(LOGINFO,
                "ARTWORK_ENCODED_OWNER op=budget_reject capacity={} decoded={} live={} count={} associated_decoded={}",
                buf.capacity(), decodedBytes, g_encodedArtworkBytes, g_encodedArtworkCount,
                g_encodedArtworkDecodedBytes);
    }
  }
  catch (...)
  {
    // The original decoded texture remains valid even if admission fails.
  }
  // Replacing an old lease may run its destructor. Never do so under the mutex.
  if (owner && owner->accounted)
    m_encodedArtworkRecovery = std::move(owner);
}

std::optional<std::array<uint8_t, 32>> CTexture::EncodedArtworkDigest() const noexcept
{
  const auto owner = AcquireEncodedArtworkRecovery();
  return owner ? std::optional{owner->digest} : std::nullopt;
}

bool CTexture::RetireDecodedArtwork(const uint8_t* exactPixels, size_t bytes) const noexcept
{
  const auto owner = AcquireEncodedArtworkRecovery();
  if (!owner || m_retiredArtwork || m_bCacheMemory || !exactPixels ||
      !m_sharedPixels || m_sharedPixels.get() != exactPixels || m_pixels != exactPixels ||
      m_sharedPixels.use_count() > 2 || bytes != m_pixelAllocationBytes ||
      bytes != owner->decodedBytes)
    return false;

  // Storage retirement is NOT content mutation. Preserve generation, revision,
  // observation token and the original decoded byte count for legacy access.
  m_artworkReloadRequested.store(false, std::memory_order_release);
  m_retiredArtwork = owner;
  m_pixels = nullptr;
  m_sharedPixels.reset();
  return true;
}

void CTextureBase::RestoreRetiredArtwork() const
{
  if (!m_retiredArtwork)
    return;
  auto recovered = CTexture::RecoverEncodedArtwork(m_retiredArtwork);
  if (!recovered || !recovered->m_pixels || recovered->m_sharedPixels ||
      recovered->m_pixelAllocationBytes != m_pixelAllocationBytes ||
      recovered->GetTextureWidth() != GetTextureWidth() ||
      recovered->GetTextureHeight() != GetTextureHeight() ||
      recovered->GetFormat() != GetFormat())
    throw std::runtime_error("Failed to restore retired artwork for explicit CPU access");
  std::array<uint8_t, 32> digest{};
  if (!SHA256(recovered->m_pixels, m_pixelAllocationBytes, digest.data()) ||
      digest != m_retiredArtwork->digest)
    throw std::runtime_error("Retired artwork content authentication failed");
  // The CPU-only decoder owns an ordinary aligned allocation. Transfer it
  // rather than copying it or creating another mutable alias.
  m_pixels = std::exchange(recovered->m_pixels, nullptr);
  recovered->m_pixelAllocationBytes = 0;
  ClearRetiredArtwork("cpu_restore");
}

void CTextureBase::ClearRetiredArtwork(const char* reason) const noexcept
{
  if (!m_retiredArtwork)
    return;
  try
  {
    CLog::Log(LOGINFO, "ARTWORK_DECODED_RETIRE op={} instance={} bytes={}",
              reason, m_retiredArtwork->identity.instance.value, m_pixelAllocationBytes);
  }
  catch (...) {}
  m_retiredArtwork.reset();
}

TextureSourceInstanceIdentity AllocateTextureSourceInstanceIdentity() noexcept
{
  auto identity = g_nextTextureSourceInstanceIdentity.load(std::memory_order_relaxed);
  while (identity != 0 && identity != UINT64_MAX)
  {
    if (g_nextTextureSourceInstanceIdentity.compare_exchange_weak(
            identity, identity + 1, std::memory_order_relaxed, std::memory_order_relaxed))
      return {identity};
  }
  return {};
}

std::shared_ptr<const char> CTexture::SourceLifetimeToken() const
{
  auto token = m_sourceLifetimeToken.load(std::memory_order_acquire);
  if (token)
    return token;

  auto created = std::make_shared<const char>(0);
  if (!m_sourceLifetimeToken.compare_exchange_strong(
          token, created, std::memory_order_acq_rel, std::memory_order_acquire))
    return token;
  return created;
}

/************************************************************************/
/*                                                                      */
/************************************************************************/
CTexture::CTexture(unsigned int width, unsigned int height, XB_FMT format)
{
  m_pixels = NULL;
  m_loadedToGPU = false;
  Allocate(width, height, format);
}

CTexture::~CTexture()
{
  ReleasePixels();
}

void CTexture::Update(unsigned int width,
                      unsigned int height,
                      unsigned int pitch,
                      XB_FMT format,
                      const unsigned char* pixels,
                      bool loadToGPU)
{
  if (pixels == NULL)
    return;

  if (format & XB_FMT_DXT_MASK)
    return;

  const auto previousGeneration = SourceGeneration().value;
  // Keep a published source alive if the replacement input aliases its bytes.
  const auto oldImmutablePixels = m_sharedPixels;
  Allocate(width, height, format);

  if (m_pixels == nullptr)
    return;

  unsigned int srcPitch = pitch ? pitch : GetPitch(width);
  unsigned int srcRows = GetRows(height);
  unsigned int dstPitch = GetPitch(m_textureWidth);
  unsigned int dstRows = GetRows(m_textureHeight);

  if (srcPitch == dstPitch)
    memcpy(m_pixels, pixels, srcPitch * std::min(srcRows, dstRows));
  else
  {
    const unsigned char *src = pixels;
    unsigned char* dst = m_pixels;
    for (unsigned int y = 0; y < srcRows && y < dstRows; y++)
    {
      memcpy(dst, src, std::min(srcPitch, dstPitch));
      src += srcPitch;
      dst += dstPitch;
    }
  }
  ClampToEdge();

  if (SourceGeneration().value == previousGeneration)
    MarkSemanticMutation();

  if (loadToGPU)
    LoadToGPU();
}

std::unique_ptr<CTexture> CTexture::LoadFromFile(const std::string& texturePath,
                                                 unsigned int idealWidth,
                                                 unsigned int idealHeight,
                                                 CAspectRatio::AspectRatio aspectRatio,
                                                 const std::string& strMimeType,
                                                 bool qualifyEncodedRecovery)
{
#if defined(TARGET_ANDROID)
  CURL url(texturePath);
  if (url.IsProtocol("androidapp"))
  {
    XFILE::CFileAndroidApp file;
    if (file.Open(url))
    {
      unsigned char* inputBuff;
      unsigned int width;
      unsigned int height;
      unsigned int inputBuffSize = file.ReadIcon(&inputBuff, &width, &height);
      file.Close();
      if (!inputBuffSize)
        return NULL;

      std::unique_ptr<CTexture> texture = CTexture::CreateTexture();
      texture->LoadFromMemory(width, height, width*4, XB_FMT_RGBA8, true, inputBuff);
      delete[] inputBuff;
      return texture;
    }
  }
#endif
  std::unique_ptr<CTexture> texture = CTexture::CreateTexture();
  if (texture->LoadFromFileInternal(texturePath, idealWidth, idealHeight, aspectRatio, strMimeType,
                                    qualifyEncodedRecovery))
    return texture;
  return {};
}

std::unique_ptr<CTexture> CTexture::LoadFromFileInMemory(unsigned char* buffer,
                                                         size_t bufferSize,
                                                         const std::string& mimeType,
                                                         unsigned int idealWidth,
                                                         unsigned int idealHeight,
                                                         CAspectRatio::AspectRatio aspectRatio)
{
  std::unique_ptr<CTexture> texture = CTexture::CreateTexture();
  if (texture->LoadFromFileInMem(buffer, bufferSize, mimeType, idealWidth, idealHeight,
                                 aspectRatio))
    return texture;
  return {};
}

bool CTexture::LoadFromFileInternal(const std::string& texturePath,
                                    unsigned int idealWidth,
                                    unsigned int idealHeight,
                                    CAspectRatio::AspectRatio aspectRatio,
                                    const std::string& strMimeType,
                                    bool qualifyEncodedRecovery)
{
  if (URIUtils::HasExtension(texturePath, ".dds"))
  { // special case for DDS images
    CDDSImage image;
    if (image.ReadFile(texturePath))
    {
      Update(image.GetWidth(), image.GetHeight(), 0, image.GetFormat(), image.GetData(), false);
      return true;
    }
    return false;
  }

  // Read image into memory to use our vfs
  XFILE::CFile file;
  std::vector<uint8_t> buf;

  if (file.LoadFile(texturePath, buf) <= 0)
    return false;

  CURL url(texturePath);
  // make sure resource:// paths are properly resolved
  if (url.IsProtocol("resource"))
  {
    std::string translatedPath;
    if (XFILE::CResourceFile::TranslatePath(url, translatedPath))
      url.Parse(translatedPath);
  }

  // handle xbt:// paths differently because it allows loading the texture directly from memory
  if (url.IsProtocol("xbt"))
  {
    XFILE::CXbtFile xbtFile;
    if (!xbtFile.Open(url))
      return false;
    if (xbtFile.GetKDFormatType())
    {
      return UploadFromMemory(xbtFile.GetImageWidth(), xbtFile.GetImageHeight(), 0, buf.data(),
                              xbtFile.GetKDFormat(), xbtFile.GetKDAlpha(), xbtFile.GetKDSwizzle());
    }
    else if (xbtFile.GetImageFormat() == XB_FMT_A8R8G8B8)
    {
      KD_TEX_ALPHA alpha = xbtFile.HasImageAlpha() ? KD_TEX_ALPHA_STRAIGHT : KD_TEX_ALPHA_OPAQUE;
      return UploadFromMemory(xbtFile.GetImageWidth(), xbtFile.GetImageHeight(), 0, buf.data(),
                              KD_TEX_FMT_SDR_BGRA8, alpha, KD_TEX_SWIZ_RGBA);
    }
    else
    {
      return false;
    }
  }

  IImage* pImage;

  if(strMimeType.empty())
    pImage = ImageFactory::CreateLoader(texturePath);
  else
    pImage = ImageFactory::CreateLoaderFromMimeType(strMimeType);

  const bool builtinDecoder = qualifyEncodedRecovery && dynamic_cast<CFFmpegImage*>(pImage);
  const CpuAllocationPolicy policy{
      qualifyEncodedRecovery ? CServiceBroker::GetRenderSystem()->GetMaxTextureSize() : 0U,
      qualifyEncodedRecovery && CServiceBroker::GetRenderSystem()->SupportsNPOT(false)};
  const auto decodeLimit = policy.maxTextureSize;
  if (!LoadIImage(pImage, buf.data(), buf.size(), idealWidth, idealHeight, aspectRatio,
                  qualifyEncodedRecovery ? &policy : nullptr))
  {
    CLog::Log(LOGDEBUG, "{} - Load of {} failed.", __FUNCTION__, CURL::GetRedacted(texturePath));
    delete pImage;
    return false;
  }
  delete pImage;

  // The diagnostic comparison is optional. Single-decode qualification retains
  // the original encoded recipe and digest without materializing a second image.
  // A later reconstruction must still authenticate against the original pixels.
  m_encodedArtworkRecovery.reset();
  if (qualifyEncodedRecovery)
  {
    const auto decodedBytes = static_cast<uint64_t>(GetPitch()) * GetRows();
    const auto encodedBytes = buf.size();
    const auto mime = strMimeType.empty() ? "image/" + CURL(texturePath).GetFileType() : strMimeType;
    const bool eligible = builtinDecoder &&
                          (mime == "image/jpeg" || mime == "image/jpg" || mime == "image/png") &&
                          GetFormat() == XB_FMT_A8R8G8B8 && GetPixelsReadOnly() &&
                          encodedBytes > 0 && encodedBytes <= 8 * 1024 * 1024 &&
                          decodedBytes > 0 && decodedBytes <= 32 * 1024 * 1024 &&
                          encodedBytes < decodedBytes;
    const char* retain = std::getenv("KODI_ARTWORK_ENCODED_OWNERSHIP");
    const char* single = std::getenv("KODI_ARTWORK_SINGLE_DECODE");
#if defined(KODI_VULKAN_QUALIFICATION_BUILD)
    const char* probe = std::getenv("KODI_ARTWORK_RECOVERY_PROBE");
    const bool diagnosticProbe = probe && std::strcmp(probe, "1") == 0;
#else
    constexpr bool diagnosticProbe = false;
#endif
    const bool retainEnabled = !retain || std::strcmp(retain, "1") == 0;
    // An explicitly requested diagnostic comparison takes precedence.
    const bool singleDecode = retainEnabled && (!single || std::strcmp(single, "1") == 0) &&
                              !diagnosticProbe;
    if (singleDecode)
    {
      if (eligible && buf.capacity() < decodedBytes && buf.capacity() <= 8 * 1024 * 1024)
      {
        RetainQualifiedEncodedArtwork(std::move(buf), mime, idealWidth, idealHeight,
                                     aspectRatio, policy);
        CLog::Log(LOGINFO,
                  "ARTWORK_SINGLE_DECODE outcome={} encoded={} decoded={}",
                  AcquireEncodedArtworkRecovery() ? "admitted" : "rejected",
                  encodedBytes, decodedBytes);
      }
      else
      {
        CLog::Log(LOGINFO, "ARTWORK_SINGLE_DECODE outcome=excluded encoded={} decoded={}",
                  encodedBytes, decodedBytes);
      }
      return true;
    }

    const char* outcome = "excluded";
    uint64_t elapsedUs = 0;
    if (eligible)
    {
      const auto start = std::chrono::steady_clock::now();
      try
      {
        auto recovered = DecodeCpuArtwork(buf.data(), buf.size(), mime, idealWidth,
                                          idealHeight, aspectRatio, policy);
        if (recovered)
        {
          const bool same = recovered->GetPixelsReadOnly() &&
                            recovered->GetTextureWidth() == GetTextureWidth() &&
                            recovered->GetTextureHeight() == GetTextureHeight() &&
                            recovered->GetWidth() == GetWidth() && recovered->GetHeight() == GetHeight() &&
                            recovered->GetOriginalWidth() == GetOriginalWidth() &&
                            recovered->GetOriginalHeight() == GetOriginalHeight() &&
                            recovered->GetPitch() == GetPitch() && recovered->GetRows() == GetRows() &&
                            recovered->GetFormat() == GetFormat() &&
                            recovered->GetOrientation() == GetOrientation() &&
                            recovered->HasAlpha() == HasAlpha() &&
                            recovered->GetSwizzle() == GetSwizzle() &&
                            recovered->GetColorspace() == GetColorspace() &&
                            recovered->GetTransfer() == GetTransfer() &&
                            std::memcmp(recovered->GetPixelsReadOnly(), GetPixelsReadOnly(),
                                        static_cast<size_t>(decodedBytes)) == 0;
          outcome = same ? "exact" : "mismatch";
        }
        else
          outcome = "decode_failed";
      }
      catch (...)
      {
        outcome = "exception";
      }
      elapsedUs = std::chrono::duration_cast<std::chrono::microseconds>(
                      std::chrono::steady_clock::now() - start).count();
    }
    CLog::Log(LOGINFO,
              "ARTWORK_RECOVERY_PROBE outcome={} encoded={} decoded={} capacity={} us={} limit={}",
              outcome, encodedBytes, decodedBytes, buf.capacity(), elapsedUs, decodeLimit);

    if (retainEnabled && std::strcmp(outcome, "exact") == 0 &&
        buf.capacity() < decodedBytes && buf.capacity() <= 8 * 1024 * 1024)
    {
      RetainQualifiedEncodedArtwork(std::move(buf), mime, idealWidth, idealHeight,
                                   aspectRatio, policy);
    }
  }
  return true;
}

bool CTexture::LoadFromFileInMem(unsigned char* buffer,
                                 size_t size,
                                 const std::string& mimeType,
                                 unsigned int idealWidth,
                                 unsigned int idealHeight,
                                 CAspectRatio::AspectRatio aspectRatio)
{
  if (!buffer || !size)
    return false;

  IImage* pImage = ImageFactory::CreateLoaderFromMimeType(mimeType);
  if (!LoadIImage(pImage, buffer, size, idealWidth, idealHeight, aspectRatio))
  {
    delete pImage;
    return false;
  }
  delete pImage;
  return true;
}

bool CTexture::LoadIImage(IImage* pImage,
                          unsigned char* buffer,
                          unsigned int bufSize,
                          unsigned int idealWidth,
                          unsigned int idealHeight,
                          CAspectRatio::AspectRatio aspectRatio,
                          const CpuAllocationPolicy* policy)
{
  if (pImage == nullptr)
    return false;

  unsigned int maxTextureSize = policy ? policy->maxTextureSize :
                                          CServiceBroker::GetRenderSystem()->GetMaxTextureSize();
  if (!pImage->LoadImageFromMemory(buffer, bufSize, maxTextureSize, maxTextureSize))
    return false;

  if (pImage->Width() == 0 || pImage->Height() == 0)
    return false;

  unsigned int width = idealWidth ? idealWidth : pImage->Width();
  unsigned int height = idealHeight ? idealHeight : pImage->Height();

  if (aspectRatio == CAspectRatio::STRETCH)
  {
    // noop
  }
  else if (aspectRatio == CAspectRatio::CENTER)
  {
    width = pImage->Width();
    height = pImage->Height();
  }
  else
  {
    float aspect = (float)(pImage->Width()) / pImage->Height();
    unsigned int heightFromWidth = (unsigned int)(width / aspect + 0.5f);
    if (aspectRatio == CAspectRatio::SCALE)
    {
      if (heightFromWidth > height)
        height = heightFromWidth;
      else
        width = (unsigned int)(height * aspect + 0.5f);
    }
    else if (aspectRatio == CAspectRatio::KEEP)
    {
      if (heightFromWidth > height)
        width = (unsigned int)(height * aspect + 0.5f);
      else
        height = heightFromWidth;
    }
  }

  if (width > maxTextureSize || height > maxTextureSize)
  {
    float aspect = (float)width / height;
    if (width >= height)
    {
      width = maxTextureSize;
      height = (unsigned int)(width / aspect + 0.5f);
    }
    else
    {
      height = maxTextureSize;
      width = (unsigned int)(height * aspect + 0.5f);
    }
  }

  // align all textures so that they have an even width
  // in some circumstances when we downsize a thumbnail
  // which has an uneven number of pixels in width
  // we crash in CPicture::ScaleImage in ffmpegs swscale
  // because it tries to access beyond the source memory
  // (happens on osx and ios)
  // UPDATE: don't just update to be on an even width;
  // ffmpegs swscale relies on a 16-byte stride on some systems
  // so the textureWidth needs to be a multiple of 16. see ffmpeg
  // swscale headers for more info.
  unsigned int textureWidth = ((width + 15) / 16) * 16;

  AllocateWithPolicy(textureWidth, height, XB_FMT_A8R8G8B8, policy);

  m_imageWidth = std::min(m_imageWidth, textureWidth);

  if (m_pixels == nullptr)
    return false;

  if (!pImage->Decode(m_pixels, width, height, GetPitch(), XB_FMT_A8R8G8B8))
    return false;

  if (pImage->Orientation())
    m_orientation = pImage->Orientation() - 1;

  m_textureAlpha = pImage->hasAlpha() ? KD_TEX_ALPHA_STRAIGHT : KD_TEX_ALPHA_OPAQUE;
  m_originalWidth = pImage->originalWidth();
  m_originalHeight = pImage->originalHeight();
  m_imageWidth = pImage->Width();
  m_imageHeight = pImage->Height();

  ClampToEdge();

  return true;
}

void CTexture::LoadToGPUAsync()
{
  // Already in main context?
  if (CServiceBroker::GetWinSystem()->HasContext())
    return;

  if (!CServiceBroker::GetWinSystem()->BindTextureUploadContext())
    return;

  LoadToGPU();

  SyncGPU();

  CServiceBroker::GetWinSystem()->UnbindTextureUploadContext();
}

bool CTexture::LoadFromMemory(unsigned int width,
                              unsigned int height,
                              unsigned int pitch,
                              XB_FMT format,
                              bool hasAlpha,
                              const unsigned char* pixels)
{
  m_imageWidth = m_originalWidth = width;
  m_imageHeight = m_originalHeight = height;
  m_format = format;
  m_textureAlpha = hasAlpha ? KD_TEX_ALPHA_STRAIGHT : KD_TEX_ALPHA_OPAQUE;
  Update(width, height, pitch, format, pixels, false);
  return true;
}

bool CTexture::UploadFromMemory(unsigned int width,
                                unsigned int height,
                                unsigned int pitch,
                                unsigned char* pixels,
                                KD_TEX_FMT format,
                                KD_TEX_ALPHA alpha,
                                KD_TEX_SWIZ swizzle)
{
  // A direct upload is not an immutable artwork publication. Retain any old
  // shared bytes through this operation in case the input aliases them.
  if (m_retiredArtwork)
  {
    MarkSemanticMutation();
    ReleasePixels();
  }
  auto oldImmutablePixels = m_sharedPixels;
  if (oldImmutablePixels)
    DetachSharedPixels();
  m_pixelAllocationBytes = 0;
  MarkRecoveryContentMutation();

  const auto oldWidth = m_textureWidth;
  const auto oldHeight = m_textureHeight;
  const auto oldFormat = m_textureFormat;
  const auto oldSwizzle = m_textureSwizzle;
  m_imageWidth = m_textureWidth = m_originalWidth = width;
  m_imageHeight = m_textureHeight = m_originalHeight = height;
  m_textureFormat = format;
  m_textureAlpha = alpha;
  m_textureSwizzle = swizzle;

  if (oldWidth != m_textureWidth || oldHeight != m_textureHeight || oldFormat != m_textureFormat ||
      oldSwizzle != m_textureSwizzle)
    MarkSemanticMutation();

  if (!SupportsFormat(m_textureFormat, m_textureSwizzle) && !ConvertToLegacy(width, height, pixels))
  {
    CLog::LogF(
        LOGERROR,
        "Failed to upload texture. Format {} and swizzle {} not supported by the texture pipeline.",
        m_textureFormat, m_textureSwizzle);

    m_loadedToGPU = true;
    return false;
  }

  if (CServiceBroker::GetAppMessenger()->IsProcessThread())
  {
    if (m_pixels)
    {
      LoadToGPU();
    }
    else
    {
      // just a borrowed buffer
      m_pixels = pixels;
      m_bCacheMemory = true;
      LoadToGPU();
      m_bCacheMemory = false;
      m_pixels = nullptr;
    }
  }
  else if (!m_pixels)
  {
    size_t size = GetPitch() * GetRows();
    constexpr size_t simdPadding{32};
    m_pixels = static_cast<unsigned char*>(KODI::MEMORY::AlignedMalloc(size + simdPadding, 32));
    if (m_pixels == nullptr)
    {
      CLog::LogF(LOGERROR, "Could not allocate {} bytes. Out of memory.", size + simdPadding);
      return false;
    }
    std::memcpy(m_pixels, pixels, size);
  }

  return true;
}

bool CTexture::LoadPaletted(unsigned int width,
                            unsigned int height,
                            unsigned int pitch,
                            XB_FMT format,
                            const unsigned char* pixels,
                            const COLOR* palette)
{
  if (pixels == NULL || palette == NULL)
    return false;

  Allocate(width, height, format);

  for (unsigned int y = 0; y < m_imageHeight; y++)
  {
    unsigned char *dest = m_pixels + y * GetPitch();
    const unsigned char *src = pixels + y * pitch;
    for (unsigned int x = 0; x < m_imageWidth; x++)
    {
      COLOR col = palette[*src++];
      *dest++ = col.b;
      *dest++ = col.g;
      *dest++ = col.r;
      *dest++ = col.x;
    }
  }
  ClampToEdge();
  return true;
}
