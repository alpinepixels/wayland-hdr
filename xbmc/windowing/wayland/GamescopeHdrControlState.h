/* Copyright (C) 2026 Team Kodi
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include <cstdint>
#include <limits>
#include <optional>
#include <string>

namespace KODI::WINDOWING::WAYLAND
{
// Protocol report only: no output authorization or Vulkan-capability inference.
struct GamescopeHdrControlReport
{
  uint64_t connectionGeneration{};
  uint32_t globalName{};
  uint64_t bindingGeneration{};
  uint64_t displayInfoGeneration{};
  bool bound{};
  bool displayInfoReceived{};
  bool hdrSupported{};
  uint32_t protocolVersion{};
  bool luminanceReceived{};
  bool targetLuminanceValid{};
  bool referenceLuminanceValid{};
  uint32_t targetMinimumTimes10000{};
  uint32_t targetMaximumNits{};
  uint32_t referenceNits{};
  std::string connectorName;

  [[nodiscard]] bool IsCurrentReport() const noexcept
  {
    return connectionGeneration != 0 && globalName != 0 && bindingGeneration != 0 &&
           displayInfoGeneration != 0 && bound && displayInfoReceived;
  }
  [[nodiscard]] bool SameDisplayIdentity(
      const GamescopeHdrControlReport& other) const noexcept
  {
    return IsCurrentReport() && other.IsCurrentReport() &&
           connectionGeneration == other.connectionGeneration &&
           globalName == other.globalName &&
           bindingGeneration == other.bindingGeneration &&
           displayInfoGeneration == other.displayInfoGeneration &&
           protocolVersion == other.protocolVersion &&
           connectorName == other.connectorName;
  }

  friend bool operator==(const GamescopeHdrControlReport&,
                         const GamescopeHdrControlReport&) = default;
};

// Pure state machine: stale callbacks must supply their original binding identity.
// A compositor report is never an output match until the window system observes one
// unambiguous selected wl_output on the exact same Wayland connection.
struct GamescopeHdrOutputObservation
{
  GamescopeHdrControlReport control;
  uint64_t outputGeneration{};
  bool outputAuthoritative{};
  bool waylandColorAuthorityKnown{};
  bool waylandColorAuthorityAvailable{};

  [[nodiscard]] bool CanQualify() const noexcept
  {
    return control.IsCurrentReport() && outputAuthoritative && outputGeneration != 0 &&
           waylandColorAuthorityKnown && !waylandColorAuthorityAvailable;
  }
  friend bool operator==(const GamescopeHdrOutputObservation&,
                         const GamescopeHdrOutputObservation&) = default;
};

// A missing wl_surface.enter is not itself an output identity. The Gamescope-only
// fallback requires an exact native surface with an accepted PRESENTED receipt,
// one live and configured wl_output on the same connection, and no observed leave.
// This is a candidate observation, never a substitute for Kodi's normal
// DisplayOutputAuthority or physical output activation.
struct GamescopeVirtualOutputEvidence
{
  uint64_t connectionGeneration{};
  uint64_t bindingGeneration{};
  uint64_t displayInfoGeneration{};
  uint64_t registryGeneration{};
  uint64_t surfaceGeneration{};
  uint32_t outputGlobalName{};
  bool currentHdrReport{};
  bool oneLiveRegistryOutput{};
  bool oneConfiguredOutput{};
  bool noEnteredOutputs{};
  bool noExplicitSurfaceLeave{};
  bool exactSurfacePresented{};

  [[nodiscard]] bool Valid() const noexcept
  {
    return connectionGeneration && bindingGeneration && displayInfoGeneration &&
           registryGeneration && surfaceGeneration && outputGlobalName && currentHdrReport &&
           oneLiveRegistryOutput && oneConfiguredOutput && noEnteredOutputs &&
           noExplicitSurfaceLeave && exactSurfacePresented;
  }
  friend bool operator==(const GamescopeVirtualOutputEvidence&,
                         const GamescopeVirtualOutputEvidence&) = default;
};

// Observer generations are in a separate namespace from normal Wayland
// DisplayOutputSnapshot generations, which prevents a fallback-to-enter
// transition from accidentally preserving an old PQ candidate identity.
class GamescopeVirtualOutputAssociation final
{
public:
  [[nodiscard]] uint64_t Observe(const GamescopeVirtualOutputEvidence& evidence) noexcept
  {
    if (!evidence.Valid() || m_nextGeneration == (uint64_t{1} << 63) - 1)
    {
      Revoke();
      return 0;
    }
    if (!m_current || *m_current != evidence)
    {
      m_current = evidence;
      m_generation = (uint64_t{1} << 63) | ++m_nextGeneration;
    }
    return m_generation;
  }
  void Revoke() noexcept
  {
    m_current.reset();
    m_generation = 0;
  }

private:
  std::optional<GamescopeVirtualOutputEvidence> m_current;
  uint64_t m_nextGeneration{};
  uint64_t m_generation{};
};

class GamescopeHdrControlState final
{
public:
  [[nodiscard]] bool Connect() noexcept
  {
    if (m_fault || m_nextConnection == std::numeric_limits<uint64_t>::max())
      return Fail();
    InvalidateReport();
    m_report.connectionGeneration = ++m_nextConnection;
    return true;
  }
  [[nodiscard]] bool Bind(uint32_t globalName, uint32_t version) noexcept
  {
    if (m_fault || !m_report.connectionGeneration || m_report.bound || !globalName ||
        version < 2 || m_nextBinding == std::numeric_limits<uint64_t>::max())
      return false;
    InvalidateReport();
    m_report.globalName = globalName;
    m_report.bindingGeneration = ++m_nextBinding;
    m_report.bound = true;
    m_report.protocolVersion = version;
    return true;
  }
  [[nodiscard]] bool DisplayInfo(uint64_t binding, uint32_t flags, const char* connector)
  {
    if (m_fault || !m_report.bound || !binding || binding != m_report.bindingGeneration)
      return false;
    if (m_nextDisplayInfo == std::numeric_limits<uint64_t>::max())
      return Fail();
    m_report.displayInfoGeneration = ++m_nextDisplayInfo;
    m_report.displayInfoReceived = true;
    m_report.hdrSupported = (flags & 0x2u) != 0; // gamescope_control.supports_hdr
    m_report.connectorName = connector ? connector : "";
    ClearLuminance();
    return true;
  }
  [[nodiscard]] bool Luminance(uint64_t binding,
                               uint32_t validFlags,
                               uint32_t minimumTimes10000,
                               uint32_t maximumNits,
                               uint32_t referenceNits) noexcept
  {
    if (m_fault || !m_report.IsCurrentReport() ||
        m_report.protocolVersion < 8 ||
        binding != m_report.bindingGeneration)
      return false;

    // Reject unknown validity bits and invalid numerical ranges.
    if ((validFlags & ~uint32_t{3}) != 0)
    {
      ClearLuminance();
      return false;
    }

    const bool target = (validFlags & 1u) != 0;
    const bool reference = (validFlags & 2u) != 0;

    if (target &&
        (maximumNits == 0 || maximumNits > 10000 ||
         minimumTimes10000 > maximumNits * uint32_t{10000}))
    {
      ClearLuminance();
      return false;
    }

    if (reference && (referenceNits == 0 || referenceNits > 10000))
    {
      ClearLuminance();
      return false;
    }

    ClearLuminance();
    m_report.luminanceReceived = true;
    m_report.targetLuminanceValid = target;
    m_report.referenceLuminanceValid = reference;

    if (target)
    {
      m_report.targetMinimumTimes10000 = minimumTimes10000;
      m_report.targetMaximumNits = maximumNits;
    }
    if (reference)
      m_report.referenceNits = referenceNits;

    return true;
  }

  [[nodiscard]] bool Remove(uint32_t name) noexcept
  {
    if (!m_report.bound || m_report.globalName != name)
      return false;
    InvalidateReport();
    return true;
  }
  void Disconnect() noexcept
  {
    InvalidateReport();
    m_report.connectionGeneration = 0;
  }
  [[nodiscard]] GamescopeHdrControlReport Snapshot() const { return m_report; }
  [[nodiscard]] bool Failed() const noexcept { return m_fault; }

private:
  void ClearLuminance() noexcept
  {
    m_report.luminanceReceived = false;
    m_report.targetLuminanceValid = false;
    m_report.referenceLuminanceValid = false;
    m_report.targetMinimumTimes10000 = 0;
    m_report.targetMaximumNits = 0;
    m_report.referenceNits = 0;
  }

  void InvalidateReport() noexcept
  {
    m_report.globalName = 0;
    m_report.bindingGeneration = 0;
    m_report.displayInfoGeneration = 0;
    m_report.bound = false;
    m_report.displayInfoReceived = false;
    m_report.hdrSupported = false;
    m_report.protocolVersion = 0;
    ClearLuminance();
    m_report.connectorName.clear();
  }
  [[nodiscard]] bool Fail() noexcept
  {
    m_fault = true;
    Disconnect();
    return false;
  }
  GamescopeHdrControlReport m_report;
  uint64_t m_nextConnection{}, m_nextBinding{}, m_nextDisplayInfo{};
  bool m_fault{};
};
} // namespace KODI::WINDOWING::WAYLAND
