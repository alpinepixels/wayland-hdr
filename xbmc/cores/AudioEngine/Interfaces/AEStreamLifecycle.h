/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "threads/Event.h"

#include <atomic>
#include <cstdint>
#include <memory>

/**
 * Generation-qualified cancellation authority for AudioEngine stream
 * lifecycle operations.
 *
 * This is deliberately distinct from:
 *
 *   AudioPacketIdentity
 *     immutable source lineage
 *
 *   CAudioTransportCancellation
 *     packet/sample writer authorization
 *
 *   IAEStream::DataReadiness
 *     bounded transport-capacity wakeup
 *
 * A lifecycle request captures the current generation when it begins.
 * Revoke() advances the generation and wakes any request waiting on the
 * previous generation.
 */
class CAEStreamLifecycleCancellation
{
public:
  using Generation = uint64_t;

  [[nodiscard]] Generation Capture() const noexcept
  {
    return m_generation.load(std::memory_order_acquire);
  }

  [[nodiscard]] bool IsRevoked(Generation generation) const noexcept
  {
    return generation == 0 || Capture() != generation;
  }

  void Revoke() noexcept
  {
    m_generation.fetch_add(1, std::memory_order_acq_rel);
    m_event.Set();
  }

  CEvent& Event() noexcept { return m_event; }

private:
  // Zero is reserved as an invalid generation.
  std::atomic<Generation> m_generation{1};

  // Auto-reset. Generation comparison, not event state, is authoritative.
  CEvent m_event;
};


/**
 * Immutable identity of one logical AudioEngine lifecycle request.
 *
 * requestSequence:
 *   uniquely names this request within one authority lifetime.
 *
 * lifecycleGeneration:
 *   names the revocation generation under which the request was admitted.
 *
 * cancellation:
 *   shared lifetime-safe authority retained by any lower layer that has
 *   accepted physical work after the caller has detached.
 */
struct AEStreamLifecycleRequest
{
  uint64_t requestSequence{0};
  CAEStreamLifecycleCancellation::Generation lifecycleGeneration{0};
  std::shared_ptr<CAEStreamLifecycleCancellation> cancellation;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return requestSequence != 0 && lifecycleGeneration != 0 && cancellation;
  }

  [[nodiscard]] bool IsRevoked() const noexcept
  {
    return !IsValid() || cancellation->IsRevoked(lifecycleGeneration);
  }

  CEvent& Event() const noexcept
  {
    return cancellation->Event();
  }
};


/**
 * Producer-side authority.
 *
 * BeginRequest() creates a generation-qualified request.
 * Revoke() supersedes all requests admitted under the previous generation.
 *
 * A stale event wake cannot revoke a newer request because IsRevoked()
 * always compares generations.
 */
class CAEStreamLifecycleAuthority
{
public:
  CAEStreamLifecycleAuthority()
    : m_cancellation(std::make_shared<CAEStreamLifecycleCancellation>())
  {
  }

  [[nodiscard]] AEStreamLifecycleRequest BeginRequest() noexcept
  {
    const uint64_t sequence =
        m_nextRequestSequence.fetch_add(1, std::memory_order_relaxed);

    return {
        sequence,
        m_cancellation->Capture(),
        m_cancellation,
    };
  }

  void Revoke() noexcept
  {
    m_cancellation->Revoke();
  }

  [[nodiscard]] CAEStreamLifecycleCancellation::Generation
  CurrentGeneration() const noexcept
  {
    return m_cancellation->Capture();
  }

private:
  // Zero remains invalid. Exhaustion is practically unreachable and is
  // deliberately not converted into a different request identity.
  std::atomic<uint64_t> m_nextRequestSequence{1};

  std::shared_ptr<CAEStreamLifecycleCancellation> m_cancellation;
};
