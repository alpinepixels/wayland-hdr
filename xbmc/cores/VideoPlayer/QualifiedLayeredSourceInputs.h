/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "DVDCodecs/Video/DVDVideoCodec.h"

#include <memory>
#include <optional>

class CVideoBuffer;

namespace KODI::VIDEO
{

/*! \brief Result of qualifying immutable layered source inputs for future execution. */
enum class QualifiedLayeredSourceInputsStatus
{
  CREATED_PRIMARY_ONLY,
  CREATED_LAYERED,
  MISSING_PRIMARY_CONTRIBUTOR,
  MISSING_PRIMARY_RESOURCE,
  STALE_TIMELINE,
  INVALID_ENHANCEMENT,
  MISMATCHED_ENHANCEMENT,
  INVALID_ASSOCIATION,
  ALLOCATION_FAILURE,
};

/*! \brief Private lifetime token for one retained primary decoded resource. */
class QualifiedPrimarySourceLifetime final
{
public:
  explicit QualifiedPrimarySourceLifetime(CVideoBuffer& buffer) noexcept;
  ~QualifiedPrimarySourceLifetime();

  QualifiedPrimarySourceLifetime(const QualifiedPrimarySourceLifetime&) = delete;
  QualifiedPrimarySourceLifetime& operator=(const QualifiedPrimarySourceLifetime&) = delete;

private:
  CVideoBuffer& m_buffer;
};

/*! \brief Immutable, non-presenting source inputs for a layered execution.
 *
 * This is a qualification boundary, not a renderer resource or a composition
 * request. It retains the primary CVideoBuffer and, when present, the owned
 * secondary decoded frame through private lifetime tokens. It deliberately
 * exposes only exact source provenance and never an AVFrame or CVideoBuffer.
 */
class QualifiedLayeredSourceInputs
{
public:
  struct CreateResult;

  [[nodiscard]] static CreateResult Create(const VideoPicture& primary,
                                            uint64_t activeTimelineGeneration) noexcept;

  [[nodiscard]] const SourceContributorIdentity& PrimaryIdentity() const noexcept
  {
    return m_primaryIdentity;
  }
  [[nodiscard]] const std::optional<SourceContributorIdentity>& EnhancementIdentity() const noexcept
  {
    return m_enhancementIdentity;
  }
  [[nodiscard]] const std::optional<LayeredContributionAssociation>& Association() const noexcept
  {
    return m_association;
  }
  [[nodiscard]] bool HasEnhancement() const noexcept { return m_enhancementIdentity.has_value(); }
  [[nodiscard]] bool IsPrimaryOnly() const noexcept { return !HasEnhancement(); }
  [[nodiscard]] bool RetainsPrimaryResource() const noexcept { return m_primaryLifetime != nullptr; }
  [[nodiscard]] bool RetainsEnhancementResource() const noexcept
  {
    return m_enhancementLifetime != nullptr;
  }
  /*! \brief Typed handoff for a renderer-local auxiliary import.
   *
   * The returned shared owner retains the decoded contributor, not an AVFrame
   * pointer.  A concrete importer may inspect its frame only during the
   * synchronous import call and must move this owner beneath its imported
   * resource lifetime before decoder staging is released.
   */
  [[nodiscard]] const std::shared_ptr<const SecondaryVideoContributorFrame>&
  EnhancementImportOwner() const noexcept
  {
    return m_enhancementLifetime;
  }
  [[nodiscard]] uint32_t EnhancementDecoderEpoch() const noexcept
  {
    return m_enhancementLifetime ? m_enhancementLifetime->GetFacts().decoderEpoch : 0;
  }
  [[nodiscard]] bool IsStructurallyValid() const noexcept;

private:
  QualifiedLayeredSourceInputs(
      SourceContributorIdentity primaryIdentity,
      std::optional<SourceContributorIdentity> enhancementIdentity,
      std::optional<LayeredContributionAssociation> association,
      std::shared_ptr<const QualifiedPrimarySourceLifetime> primaryLifetime,
      std::shared_ptr<const SecondaryVideoContributorFrame> enhancementLifetime) noexcept;

  SourceContributorIdentity m_primaryIdentity;
  std::optional<SourceContributorIdentity> m_enhancementIdentity;
  std::optional<LayeredContributionAssociation> m_association;
  // Destruction is deliberately reverse declaration order: the secondary
  // resource releases before the primary resource on terminal teardown.
  std::shared_ptr<const QualifiedPrimarySourceLifetime> m_primaryLifetime;
  std::shared_ptr<const SecondaryVideoContributorFrame> m_enhancementLifetime;
};

struct QualifiedLayeredSourceInputs::CreateResult
{
  QualifiedLayeredSourceInputsStatus status{
      QualifiedLayeredSourceInputsStatus::MISSING_PRIMARY_CONTRIBUTOR};
  std::optional<QualifiedLayeredSourceInputs> inputs;

  [[nodiscard]] bool IsCreated() const noexcept
  {
    return (status == QualifiedLayeredSourceInputsStatus::CREATED_PRIMARY_ONLY ||
            status == QualifiedLayeredSourceInputsStatus::CREATED_LAYERED) &&
           inputs.has_value();
  }
};

} // namespace KODI::VIDEO
