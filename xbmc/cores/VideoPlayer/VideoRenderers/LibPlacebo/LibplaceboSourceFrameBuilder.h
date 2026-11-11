/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboSourceFrameDescription.h"
#include "RendererSlots.h"
#include "RendererWork.h"
#include "cores/VideoPlayer/VideoColorRenderRequest.h"
#include "cores/VideoPlayer/VideoRenderers/RendererQualifiedExecution.h"

#include <memory>
#include <optional>
#include <vector>

namespace KODI::VIDEO::LIBPLACEBO
{

class LibplaceboPreparedFrame
{
public:
  LibplaceboPreparedFrame(const LibplaceboPreparedFrame&) = delete;
  LibplaceboPreparedFrame& operator=(const LibplaceboPreparedFrame&) = delete;
  LibplaceboPreparedFrame(LibplaceboPreparedFrame&&) noexcept = default;
  LibplaceboPreparedFrame& operator=(LibplaceboPreparedFrame&&) noexcept = default;
  ~LibplaceboPreparedFrame() = default;

  [[nodiscard]] const RendererSlotHandle& Slot() const { return m_borrow.Slot(); }
  [[nodiscard]] const PresentationResourceLease& Resource() const { return m_borrow.Resource(); }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const
  {
    return m_borrow.ExecutionContext();
  }
  [[nodiscard]] const LibplaceboImportedResourceBundle& Imported() const
  {
    return m_borrow.Bundle();
  }
  [[nodiscard]] const pl_frame& Frame() const { return m_frame; }
  [[nodiscard]] pl_frame& Frame() { return m_frame; }

private:
  friend class CLibplaceboSourceFrameBuilder;
  LibplaceboPreparedFrame(LibplaceboImportedResourceBorrow borrow,
                          std::unique_ptr<LibplaceboFrameDescriptionBacking> backing,
                          pl_frame frame)
    : m_borrow(std::move(borrow)),
      m_backing(std::move(backing)),
      m_frame(frame)
  {
  }

  // This lifetime borrow is not pl_tex ownership and it is not render-work
  // authority. Its sole job is to keep the exact imported bundle alive while
  // this call-scoped description is in use.
  LibplaceboImportedResourceBorrow m_borrow;
  std::unique_ptr<LibplaceboFrameDescriptionBacking> m_backing;
  pl_frame m_frame{};
};

/*!
 * One logical presentation can later contain multiple prepared contributors.
 * A residual-qualified P7 execution may retain a second, address-stable EL
 * description. The primary remains the only top-level render input.
 */
class LibplaceboPreparedPresentation
{
public:
  LibplaceboPreparedPresentation(const LibplaceboPreparedPresentation&) = delete;
  LibplaceboPreparedPresentation& operator=(const LibplaceboPreparedPresentation&) = delete;
  LibplaceboPreparedPresentation(LibplaceboPreparedPresentation&&) noexcept = default;
  LibplaceboPreparedPresentation& operator=(LibplaceboPreparedPresentation&&) noexcept = default;

  [[nodiscard]] const VideoPictureIdentity& Identity() const { return m_identity; }
  [[nodiscard]] const std::vector<LibplaceboPreparedFrame>& Frames() const { return m_frames; }
  [[nodiscard]] std::vector<LibplaceboPreparedFrame>& Frames() { return m_frames; }

private:
  friend class CLibplaceboSourceFrameBuilder;
  LibplaceboPreparedPresentation(VideoPictureIdentity identity,
                                 LibplaceboPreparedFrame primary,
                                 std::optional<LibplaceboPreparedFrame> enhancement)
    : m_identity(identity)
  {
    m_frames.reserve(enhancement ? 2 : 1);
    m_frames.emplace_back(std::move(primary));
    if (enhancement)
    {
      m_frames.emplace_back(std::move(*enhancement));
#if PL_API_VER >= 367 && defined(PL_HAVE_DOVI)
      m_frames.front().Frame().enhancement_layer = &m_frames.back().Frame();
#endif
    }
  }

  VideoPictureIdentity m_identity;
  std::vector<LibplaceboPreparedFrame> m_frames;
};

enum class LibplaceboFrameBuildStatus
{
  SUCCESS,
  STALE_SLOT,
  STALE_PRESENTATION,
  STALE_RESOURCE,
  STALE_CONTEXT,
  RETIRING_RESOURCE,
  INVALID_IMPORTED_RESOURCE,
  INVALID_SOURCE_COLOR,
  INVALID_CROP,
  INVALID_LAYOUT,
  UNSUPPORTED_FIELD_REALIZATION,
};

struct LibplaceboFrameBuildRequest
{
  LibplaceboFrameBuildRequest(LibplaceboImportedResourceBorrow primary,
                              const KODI::VIDEO::VideoColorRenderRequest* color = nullptr,
                              const KODI::VIDEO::QualifiedVideoExecution* qualified = nullptr,
                              RendererFieldRealizationIdentity realization = {},
                              std::optional<LibplaceboImportedResourceBorrow> auxiliary = std::nullopt,
                              bool diagnosticP7BlOnly = false)
    : imported(std::move(primary)),
      colorRequest(color),
      execution(qualified),
      fieldRealization(realization),
      enhancement(std::move(auxiliary)),
      diagnosticP7BlOnly(diagnosticP7BlOnly)
  {
  }

  LibplaceboImportedResourceBorrow imported;
  // Compatibility input for existing PROCESS-only callers. New execution
  // transport uses execution and keeps DIRECT distinct from this request.
  const KODI::VIDEO::VideoColorRenderRequest* colorRequest{};
  const KODI::VIDEO::QualifiedVideoExecution* execution{};
  RendererFieldRealizationIdentity fieldRealization{};
  // Present only for the exact, imported EL lease of a residual-qualified
  // Profile-7 execution. Its lifetime remains a normal slot-resource borrow.
  std::optional<LibplaceboImportedResourceBorrow> enhancement;
  // Default-off runtime diagnostic. It never alters policy, resource, or
  // presentation ownership. It only makes the transient libplacebo input a
  // plain BL PQ/BT.2020 frame for an otherwise-qualified Profile-7 request.
  bool diagnosticP7BlOnly{false};
};

struct LibplaceboFrameBuildResult
{
  LibplaceboFrameBuildStatus status{LibplaceboFrameBuildStatus::INVALID_IMPORTED_RESOURCE};
  std::optional<LibplaceboPreparedPresentation> prepared;
  const char* rejectionPredicate{};

  [[nodiscard]] bool IsSuccess() const { return status == LibplaceboFrameBuildStatus::SUCCESS; }
};

/*!
 * Backend-neutral, transient source-frame builder. It only consumes validated
 * source representation facts and borrowed uploaded textures; it never reads
 * output policy, owns textures, registers work, or produces completion.
 */
class CLibplaceboSourceFrameBuilder
{
public:
  [[nodiscard]] LibplaceboFrameBuildResult BuildPrimary(LibplaceboFrameBuildRequest request) const;
};

} // namespace KODI::VIDEO::LIBPLACEBO
