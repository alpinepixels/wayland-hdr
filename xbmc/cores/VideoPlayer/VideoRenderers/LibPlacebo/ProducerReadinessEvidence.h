/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "ExternalImageDeviceDomain.h"
#include "ExternalImageExportIdentity.h"
#include "GraphicsExecutionContext.h"
#include "LibplaceboResourceIdentity.h"

namespace KODI::VIDEO::LIBPLACEBO
{

enum class ProducerReadinessKind
{
  PRODUCER_SYNCHRONIZED,
  CONTEXT_ORDERED,
};

enum class ProducerReadinessValidation
{
  READY,
  MISSING_EVIDENCE,
  RESOURCE_MISMATCH,
  DEVICE_MISMATCH,
  CONTEXT_MISMATCH,
  STALE_GENERATION,
  INVALID_EVIDENCE,
};

struct ProducerReadinessEvidence
{
  ProducerReadinessKind kind{ProducerReadinessKind::PRODUCER_SYNCHRONIZED};
  LibplaceboResourceIdentity resource;
  ExternalImageExportIdentity externalResource;
  ExternalImageDeviceDomainIdentity producerDevice;
  GraphicsExecutionContextIdentity executionContext;

  [[nodiscard]] bool IsStructurallyValid() const
  {
    if (!resource.IsStructurallyValid() || !producerDevice.IsValid())
      return false;
    if (kind == ProducerReadinessKind::PRODUCER_SYNCHRONIZED)
      return externalResource.IsValid() && !executionContext.IsValid();
    return kind == ProducerReadinessKind::CONTEXT_ORDERED && executionContext.IsValid() &&
           !externalResource.IsValid() && executionContext.physicalDevice == producerDevice;
  }

  [[nodiscard]] static ProducerReadinessEvidence ProducerSynchronized(
      const LibplaceboResourceIdentity& resource,
      const ExternalImageDeviceDomainIdentity& producerDevice,
      const ExternalImageExportIdentity& externalResource)
  {
    return {ProducerReadinessKind::PRODUCER_SYNCHRONIZED, resource, externalResource,
            producerDevice, {}};
  }

  [[nodiscard]] static ProducerReadinessEvidence ContextOrdered(
      const LibplaceboResourceIdentity& resource,
      const GraphicsExecutionContextIdentity& executionContext)
  {
    return {ProducerReadinessKind::CONTEXT_ORDERED, resource, {}, executionContext.physicalDevice,
            executionContext};
  }
};

[[nodiscard]] inline ProducerReadinessValidation ValidateProducerReadiness(
    const ProducerReadinessEvidence* evidence,
    const LibplaceboResourceIdentity& resource,
    const ExternalImageDeviceDomainIdentity& consumerDevice,
    const GraphicsExecutionContextIdentity& consumerContext,
    const ExternalImageExportIdentity& externalResource = {})
{
  if (evidence == nullptr)
    return ProducerReadinessValidation::MISSING_EVIDENCE;
  if (!evidence->IsStructurallyValid())
    return ProducerReadinessValidation::INVALID_EVIDENCE;
  if (!(evidence->resource == resource))
    return ProducerReadinessValidation::RESOURCE_MISMATCH;
  if (evidence->producerDevice != consumerDevice)
    return ProducerReadinessValidation::DEVICE_MISMATCH;
  if (evidence->kind == ProducerReadinessKind::PRODUCER_SYNCHRONIZED)
    return evidence->externalResource == externalResource
               ? ProducerReadinessValidation::READY
               : ProducerReadinessValidation::STALE_GENERATION;
  return evidence->executionContext == consumerContext
             ? ProducerReadinessValidation::READY
             : ProducerReadinessValidation::CONTEXT_MISMATCH;
}

} // namespace KODI::VIDEO::LIBPLACEBO
