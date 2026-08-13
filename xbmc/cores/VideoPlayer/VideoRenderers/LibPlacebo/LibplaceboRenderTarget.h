/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboBackend.h"
#include "RendererCompletion.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

namespace KODI::VIDEO::LIBPLACEBO
{

/*!\brief Backend-neutral facts for the first high-precision target class. */
enum class LibplaceboRenderTargetFormat
{
  NONE,
  FLOAT_RGBA_16_OR_BETTER,
};

/*!\brief Exact replacement lifetime of one backend-neutral render target. */
struct LibplaceboRenderTargetIdentity
{
  GraphicsExecutionContextIdentity executionContext;
  uint64_t targetGeneration{};

  [[nodiscard]] bool IsValid() const { return executionContext.IsValid() && targetGeneration != 0; }

  [[nodiscard]] bool operator==(const LibplaceboRenderTargetIdentity& other) const
  {
    return executionContext == other.executionContext && targetGeneration == other.targetGeneration;
  }

  [[nodiscard]] bool operator!=(const LibplaceboRenderTargetIdentity& other) const
  {
    return !(*this == other);
  }
};

struct LibplaceboRenderTargetDescriptor
{
  LibplaceboRenderTargetIdentity identity;
  uint32_t width{};
  uint32_t height{};
  LibplaceboRenderTargetFormat format;

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return identity.IsValid() && width != 0 && height != 0 &&
           format != LibplaceboRenderTargetFormat::NONE;
  }
};

/*!\brief Explicit, presently test-only, target allocation input.
 *
 * The provider issues the target generation. Callers supply neither a target
 * identity nor a source/output-policy-derived size.
 */
struct LibplaceboRenderTargetRequest
{
  GraphicsExecutionContextIdentity executionContext;
  uint32_t width{};
  uint32_t height{};

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return executionContext.IsValid() && width != 0 && height != 0;
  }
};

enum class LibplaceboRenderTargetAdmission
{
  ACCEPTED,
  INVALID_DESCRIPTOR,
  UNSUPPORTED_CONTEXT,
  STALE_CONTEXT,
  UNAVAILABLE,
};

enum class LibplaceboRenderTargetLifecycle
{
  EMPTY,
  ACTIVE,
  RETIRING,
  TERMINAL,
};

enum class LibplaceboRenderTargetStatus
{
  SUCCESS,
  PENDING_BORROW,
  STALE_TARGET,
  STALE_CONTEXT,
  INVALID_STATE,
  UNSUPPORTED,
  UNAVAILABLE,
  BACKEND_OR_DEVICE_LOST,
};

/*!
 * Neutral target facts borrowed by later rendering. This deliberately is not
 * a color-qualified pl_frame and therefore cannot authorize rendering.
 */
struct LibplaceboRenderTargetView
{
  LibplaceboRenderTargetDescriptor descriptor;
  pl_tex texture{};

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return descriptor.IsStructurallyValid() && texture != nullptr;
  }
};

class LibplaceboRenderTargetResource;

class LibplaceboRenderTargetBorrow
{
public:
  LibplaceboRenderTargetBorrow() = default;
  LibplaceboRenderTargetBorrow(const LibplaceboRenderTargetBorrow&) = delete;
  LibplaceboRenderTargetBorrow& operator=(const LibplaceboRenderTargetBorrow&) = delete;
  LibplaceboRenderTargetBorrow(LibplaceboRenderTargetBorrow&&) noexcept;
  LibplaceboRenderTargetBorrow& operator=(LibplaceboRenderTargetBorrow&&) noexcept;
  ~LibplaceboRenderTargetBorrow();

  [[nodiscard]] bool IsValid() const { return m_resource != nullptr; }
  [[nodiscard]] const LibplaceboRenderTargetView& View() const { return m_view; }
  void Reset();

private:
  friend class LibplaceboRenderTargetResource;
  LibplaceboRenderTargetBorrow(LibplaceboRenderTargetResource& resource,
                               LibplaceboRenderTargetView view);
  LibplaceboRenderTargetResource* m_resource{};
  LibplaceboRenderTargetView m_view;
};

/*!
 * Move-only neutral owner of one libplacebo-created destination texture.
 * Destruction is explicit and exact-context qualified; its destructor never
 * calls pl_tex_destroy.
 */
class LibplaceboRenderTargetResource
{
public:
  LibplaceboRenderTargetResource(const LibplaceboRenderTargetResource&) = delete;
  LibplaceboRenderTargetResource& operator=(const LibplaceboRenderTargetResource&) = delete;
  LibplaceboRenderTargetResource(LibplaceboRenderTargetResource&&) = delete;
  LibplaceboRenderTargetResource& operator=(LibplaceboRenderTargetResource&&) = delete;
  ~LibplaceboRenderTargetResource() = default;

  [[nodiscard]] const LibplaceboRenderTargetDescriptor& Descriptor() const { return m_descriptor; }
  [[nodiscard]] LibplaceboRenderTargetLifecycle Lifecycle() const { return m_lifecycle; }
  [[nodiscard]] uint32_t BorrowCount() const { return m_borrows; }
  [[nodiscard]] uint32_t OutstandingUseCount() const;
  [[nodiscard]] std::optional<LibplaceboRenderTargetBorrow> Borrow();
  [[nodiscard]] LibplaceboRenderTargetStatus RequestRetirement();
  [[nodiscard]] LibplaceboRenderTargetStatus Retire(const LibplaceboBackendSnapshot& backend,
                                                    void (*destroy)(pl_gpu, pl_tex*));

  [[nodiscard]] LibplaceboRenderTargetStatus RegisterWork(
      const RendererWorkIdentity& work,
      const GraphicsExecutionContextIdentity& context);
  [[nodiscard]] LibplaceboRenderTargetStatus CancelWork(
      const RendererWorkIdentity& work,
      const GraphicsExecutionContextIdentity& context);
  [[nodiscard]] LibplaceboRenderTargetStatus ReconcileWork(
      const RendererCompletionToken& completion);

private:
  friend class LibplaceboRenderTargetBorrow;
  friend class COpenGLLibplaceboRenderTargetProvider;
  LibplaceboRenderTargetResource(LibplaceboRenderTargetDescriptor descriptor, pl_tex texture)
    : m_descriptor(std::move(descriptor)),
      m_texture(texture),
      m_lifecycle(LibplaceboRenderTargetLifecycle::ACTIVE)
  {
  }
  void ReleaseBorrow();
  LibplaceboRenderTargetDescriptor m_descriptor;
  pl_tex m_texture{};
  LibplaceboRenderTargetLifecycle m_lifecycle{LibplaceboRenderTargetLifecycle::EMPTY};
  uint32_t m_borrows{};
  std::vector<RendererCompletionToken> m_outstandingWork;
  bool m_retirementRequested{};
};

/*!\brief Backend-neutral target-provider admission boundary.
 *
 * Allocation is implemented by backend providers in S05. Binding a target
 * into a color-qualified render request and presentation remain deferred, so
 * the interface exposes only neutral target facts.
 */
class ILibplaceboRenderTargetProvider
{
public:
  virtual ~ILibplaceboRenderTargetProvider() = default;

  [[nodiscard]] virtual LibplaceboRenderTargetAdmission CanProvide(
      const LibplaceboBackendSnapshot& backend,
      const LibplaceboRenderTargetRequest& request) const = 0;
};

} // namespace KODI::VIDEO::LIBPLACEBO
