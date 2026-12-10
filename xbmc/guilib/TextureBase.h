/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/TextureFormats.h"
#include "guilib/TextureScaling.h"
#include "guilib/TextureSourceIdentity.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

struct EncodedArtworkRecovery;

/*!
\ingroup textures
\brief Base texture class, which holds the state of the texture, as well as all conversion functions.
*/
class CTextureBase
{

public:
  CTextureBase() = default;
  ~CTextureBase() = default;

  bool HasAlpha() const { return m_textureAlpha != KD_TEX_ALPHA_OPAQUE; }
  void SetAlpha(bool hasAlpha)
  {
    const auto alpha = hasAlpha ? KD_TEX_ALPHA_STRAIGHT : KD_TEX_ALPHA_OPAQUE;
    if (m_textureAlpha != alpha)
    {
      RestoreRetiredArtwork();
      m_textureAlpha = alpha;
      MarkSemanticMutation();
    }
  }

  /*! \brief sets mipmapping. do not use in new code. will be replaced with proper scaling. */
  void SetMipmapping();
  /*! \brief return true if we want to mipmap */
  bool IsMipmapped() const { return m_mipmapping; }

  /*! \brief sets the scaling method. scanout systems might support more than NN/linear. */
  void SetScalingMethod(TEXTURE_SCALING scalingMethod);
  /*! \brief returns the scaling method. */
  TEXTURE_SCALING GetScalingMethod() const { return m_scalingMethod; }
  [[nodiscard]] TextureSourceGeneration SourceGeneration() const noexcept { return m_sourceGeneration; }

  [[nodiscard]] uint64_t RecoveryContentRevision() const noexcept { return m_recoveryContentRevision; }

  // Weak-only observation of this exact immutable content and rendering generation.
  // Acquire under the existing serialized texture observation contract. Workers
  // may test expiry, but must never lock or retain a strong reference to the token.
  [[nodiscard]] std::weak_ptr<const char> RecoveryObservationToken() const;

  int32_t GetOrientation() const { return m_orientation; }
  void SetOrientation(int orientation)
  {
    if (m_orientation != orientation)
    {
      RestoreRetiredArtwork();
      m_orientation = orientation;
      MarkSemanticMutation();
    }
  }

  /*! \brief retains a shadow copy of the texture on the CPU side. */
  void SetCacheMemory(bool bCacheMemory)
  {
    if (bCacheMemory && m_retiredArtwork)
    {
      RestoreRetiredArtwork();
      MarkSemanticMutation();
    }
    m_bCacheMemory = bCacheMemory;
  }
  /*! \brief returns true if a shadow copy is kept on the CPU side. */
  bool GetCacheMemory() const { return m_bCacheMemory; }

  /*! \brief Legacy writable access. Detaches published immutable storage before exposing it. */
  uint8_t* GetPixels() const
  {
    if (m_retiredArtwork)
    {
      RestoreRetiredArtwork();
      MarkSemanticMutation();
      return m_pixels;
    }
    if (m_sharedPixels)
      DetachSharedPixels();
    else
      MarkRecoveryContentMutation();
    return m_pixels;
  }
  // Storage observation only; does not materialize retired artwork.
  [[nodiscard]] const uint8_t* GetPixelsReadOnly() const noexcept { return m_pixels; }
  [[nodiscard]] bool HasRetiredArtwork() const noexcept { return bool(m_retiredArtwork); }

  // Only call at a completed artwork publication boundary, with no outstanding
  // writable aliases. Failure leaves the ordinary owned staging allocation intact.
  [[nodiscard]] bool PublishImmutablePixels() noexcept;
  [[nodiscard]] std::shared_ptr<const uint8_t> SharedImmutablePixels(size_t bytes) const noexcept;

  /*! \brief return the size of one row in bytes. */
  uint32_t GetPitch() const { return GetPitch(m_textureWidth); }
  /*! \brief return the number of rows (number of blocks in the Y direction). */
  uint32_t GetRows() const { return GetRows(m_textureHeight); }
  /*! \brief return the total width of the texture, which might be scaled to fit its displayed size. */
  uint32_t GetTextureWidth() const { return m_textureWidth; }
  /*! \brief return the total height of the texture, which might be scaled to fit its displayed size. */
  uint32_t GetTextureHeight() const { return m_textureHeight; }
  /*! \brief return the total width of "active" area, which might be equal or lower than the texture width due to alignment. */
  uint32_t GetWidth() const { return m_imageWidth; }
  /*! \brief return the total height of "active" area, which might be equal or lower than the texture height due to alignment. */
  uint32_t GetHeight() const { return m_imageHeight; }
  /*! \brief return the original width of the image, before scaling/cropping */
  uint32_t GetOriginalWidth() const { return m_originalWidth; }
  /*! \brief return the original height of the image, before scaling/cropping */
  uint32_t GetOriginalHeight() const { return m_originalHeight; }
  XB_FMT GetFormat() const { return m_format; }
  /*! \brief return the texture swizzle */
  KD_TEX_SWIZ GetSwizzle() const { return m_textureSwizzle; }
  [[nodiscard]] KD_TEX_COL GetColorspace() const { return m_textureColorspace; }
  [[nodiscard]] KD_TEX_TRANSFER GetTransfer() const { return m_textureTransfer; }

  // allocates staging texture space.
  void Allocate(uint32_t width, uint32_t height, XB_FMT format);
  void ClampToEdge();

  /*! \brief rounds to power of two. deprecated. */
  static uint32_t PadPow2(uint32_t x);
  /*! \brief swaps the blue/red channel. deprecated in this form. */
  static bool SwapBlueRed(
      uint8_t* pixels, uint32_t height, uint32_t pitch, uint32_t elements = 4, uint32_t offset = 0);

protected:
  struct CpuAllocationPolicy
  {
    uint32_t maxTextureSize;
    bool supportsNPOT;
  };
  void AllocateWithPolicy(uint32_t width, uint32_t height, XB_FMT format,
                          const CpuAllocationPolicy* policy);

  // helpers for computation of texture parameters for compressed textures
  uint32_t GetPitch(uint32_t width) const;
  uint32_t GetRows(uint32_t height) const;
  uint32_t GetBlockWidth() const;
  uint32_t GetBlockHeight() const;
  /*! \brief return the size of a compression block (tile) in bytes. */
  uint32_t GetBlockSize() const;

  void SetKDFormat(XB_FMT xbFMT);
  void MarkSemanticMutation() const noexcept;
  void MarkRecoveryContentMutation() const noexcept;
  void ReleasePixels() noexcept;
  void DetachSharedPixels() const;
  // Exceptional explicit CPU access only. Normal Vulkan draws never call this.
  void RestoreRetiredArtwork() const;
  void ClearRetiredArtwork(const char* reason) const noexcept;

  /*! \brief Textures might be in a single/dual channel format with L/A/I/LA swizzle. DX and GLES 2.0 don't 
  handle some/all at the moment. This function can convert the texture into a traditional BGRA format.*/
  bool ConvertToLegacy(uint32_t width, uint32_t height, uint8_t* src);

  uint32_t m_imageWidth{0};
  uint32_t m_imageHeight{0};
  uint32_t m_textureWidth{0};
  uint32_t m_textureHeight{0};
  uint32_t m_originalWidth{0}; ///< original image width before scaling or cropping
  uint32_t m_originalHeight{0}; ///< original image height before scaling or cropping

  mutable uint8_t* m_pixels{nullptr};
  // Nonzero only for a known owned allocation from Allocate(), excluding SIMD padding.
  size_t m_pixelAllocationBytes{0};
  mutable std::shared_ptr<const uint8_t> m_sharedPixels;
  mutable std::shared_ptr<const EncodedArtworkRecovery> m_retiredArtwork;
  bool m_loadedToGPU{false};

  KD_TEX_FMT m_textureFormat{KD_TEX_FMT_UNKNOWN}; // new Kodi texture format
  KD_TEX_SWIZ m_textureSwizzle{KD_TEX_SWIZ_RGBA};
  KD_TEX_COL m_textureColorspace{KD_TEX_COL_REC709};
  KD_TEX_TRANSFER m_textureTransfer{KD_TEX_TRANSFER_SRGB};
  KD_TEX_ALPHA m_textureAlpha{KD_TEX_ALPHA_STRAIGHT};

  XB_FMT m_format{XB_FMT_UNKNOWN}; // legacy XB format, deprecated
  int32_t m_orientation{0};
  bool m_mipmapping{false};
  TEXTURE_SCALING m_scalingMethod{TEXTURE_SCALING::LINEAR};
  bool m_bCacheMemory{false};
  mutable TextureSourceGeneration m_sourceGeneration{1};
  mutable uint64_t m_recoveryContentRevision{1};
  mutable std::shared_ptr<const char> m_recoveryObservationToken;
  bool m_sourceInitialized{false};
};
