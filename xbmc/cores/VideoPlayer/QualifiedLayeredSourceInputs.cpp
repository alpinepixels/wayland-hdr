/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "QualifiedLayeredSourceInputs.h"

#include "Buffers/VideoBuffer.h"

#include <new>
#include <utility>

namespace KODI::VIDEO
{

QualifiedPrimarySourceLifetime::QualifiedPrimarySourceLifetime(CVideoBuffer& buffer) noexcept
  : m_buffer(buffer)
{
  m_buffer.Acquire();
}

QualifiedPrimarySourceLifetime::~QualifiedPrimarySourceLifetime()
{
  m_buffer.Release();
}

QualifiedLayeredSourceInputs::QualifiedLayeredSourceInputs(
    SourceContributorIdentity primaryIdentity,
    std::optional<SourceContributorIdentity> enhancementIdentity,
    std::optional<LayeredContributionAssociation> association,
    std::shared_ptr<const QualifiedPrimarySourceLifetime> primaryLifetime,
    std::shared_ptr<const SecondaryVideoContributorFrame> enhancementLifetime) noexcept
  : m_primaryIdentity(primaryIdentity),
    m_enhancementIdentity(std::move(enhancementIdentity)),
    m_association(std::move(association)),
    m_primaryLifetime(std::move(primaryLifetime)),
    m_enhancementLifetime(std::move(enhancementLifetime))
{
}

bool QualifiedLayeredSourceInputs::IsStructurallyValid() const noexcept
{
  if (!m_primaryIdentity.IsValid() || !m_primaryLifetime)
    return false;
  if (m_association &&
      ValidateLayeredContributionAssociation(m_association, m_primaryIdentity,
                                             m_primaryIdentity.timelineGeneration) !=
          LayeredContributionAssociationValidation::ACCEPTED)
  {
    return false;
  }
  if (!m_enhancementIdentity)
    return !m_enhancementLifetime;
  return m_enhancementIdentity->IsValid() &&
         m_enhancementIdentity->timelineGeneration == m_primaryIdentity.timelineGeneration &&
         m_enhancementLifetime && m_enhancementLifetime->IsValid() &&
         m_enhancementLifetime->GetIdentity() == *m_enhancementIdentity;
}

QualifiedLayeredSourceInputs::CreateResult QualifiedLayeredSourceInputs::Create(
    const VideoPicture& primary,
    uint64_t activeTimelineGeneration) noexcept
{
  const SourceContributorIdentity primaryIdentity = primary.sourceContributorIdentity;
  if (!primaryIdentity.IsValid())
    return {QualifiedLayeredSourceInputsStatus::MISSING_PRIMARY_CONTRIBUTOR, std::nullopt};
  if (activeTimelineGeneration == 0 ||
      primaryIdentity.timelineGeneration != activeTimelineGeneration ||
      (primary.identity.IsValid() &&
       primary.identity.timelineGeneration != activeTimelineGeneration))
  {
    return {QualifiedLayeredSourceInputsStatus::STALE_TIMELINE, std::nullopt};
  }
  if (primary.videoBuffer == nullptr)
    return {QualifiedLayeredSourceInputsStatus::MISSING_PRIMARY_RESOURCE, std::nullopt};

  std::optional<SourceContributorIdentity> enhancementIdentity;
  std::shared_ptr<const SecondaryVideoContributorFrame> enhancementLifetime;
  if (primary.enhancementContributor)
  {
    if (!primary.enhancementContributor->IsValid())
      return {QualifiedLayeredSourceInputsStatus::INVALID_ENHANCEMENT, std::nullopt};

    enhancementIdentity = primary.enhancementContributor->GetIdentity();
    if (enhancementIdentity->timelineGeneration != activeTimelineGeneration)
      return {QualifiedLayeredSourceInputsStatus::STALE_TIMELINE, std::nullopt};

    if (primary.layeredContribution)
    {
      if (ValidateLayeredContributionAssociation(primary.layeredContribution, primaryIdentity,
                                                 activeTimelineGeneration) !=
              LayeredContributionAssociationValidation::ACCEPTED ||
          *enhancementIdentity != primary.layeredContribution->enhancement)
      {
        return {QualifiedLayeredSourceInputsStatus::INVALID_ASSOCIATION, std::nullopt};
      }
    }
    else if (*enhancementIdentity != primaryIdentity)
    {
      // The only current proof without external association authority is a
      // packed access unit, which must retain one exact source identity.
      return {QualifiedLayeredSourceInputsStatus::MISMATCHED_ENHANCEMENT, std::nullopt};
    }

    enhancementLifetime = primary.enhancementContributor;
  }
  else if (primary.layeredContribution &&
           ValidateLayeredContributionAssociation(primary.layeredContribution, primaryIdentity,
                                                  activeTimelineGeneration) !=
               LayeredContributionAssociationValidation::ACCEPTED)
  {
    return {QualifiedLayeredSourceInputsStatus::INVALID_ASSOCIATION, std::nullopt};
  }

  try
  {
    auto primaryLifetime = std::make_shared<QualifiedPrimarySourceLifetime>(*primary.videoBuffer);
    const auto status = enhancementLifetime ? QualifiedLayeredSourceInputsStatus::CREATED_LAYERED
                                            : QualifiedLayeredSourceInputsStatus::CREATED_PRIMARY_ONLY;
    return {status,
            QualifiedLayeredSourceInputs{primaryIdentity, std::move(enhancementIdentity),
                                         primary.layeredContribution, std::move(primaryLifetime),
                                         std::move(enhancementLifetime)}};
  }
  catch (const std::bad_alloc&)
  {
    return {QualifiedLayeredSourceInputsStatus::ALLOCATION_FAILURE, std::nullopt};
  }
}

} // namespace KODI::VIDEO
