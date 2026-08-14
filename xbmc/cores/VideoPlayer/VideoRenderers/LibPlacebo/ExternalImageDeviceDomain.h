/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstdint>

namespace KODI::VIDEO::LIBPLACEBO
{

/*!\brief Opaque producer-published physical-device compatibility token. */
struct ExternalImageDeviceDomainIdentity
{
  uint64_t value{};

  [[nodiscard]] bool IsValid() const { return value != 0; }
  [[nodiscard]] bool operator==(const ExternalImageDeviceDomainIdentity& other) const
  {
    return value == other.value;
  }
  [[nodiscard]] bool operator!=(const ExternalImageDeviceDomainIdentity& other) const
  {
    return !(*this == other);
  }
};

enum class ExternalImageDeviceDomainAdmission
{
  ACCEPTED,
  MISSING_DECODE_DOMAIN,
  MISSING_IMPORT_DOMAIN,
  INCOMPATIBLE_DOMAIN,
};

[[nodiscard]] inline ExternalImageDeviceDomainAdmission AdmitExternalImageDeviceDomain(
    const ExternalImageDeviceDomainIdentity& decode,
    const ExternalImageDeviceDomainIdentity& import)
{
  if (!decode.IsValid())
    return ExternalImageDeviceDomainAdmission::MISSING_DECODE_DOMAIN;
  if (!import.IsValid())
    return ExternalImageDeviceDomainAdmission::MISSING_IMPORT_DOMAIN;
  return decode == import ? ExternalImageDeviceDomainAdmission::ACCEPTED
                          : ExternalImageDeviceDomainAdmission::INCOMPATIBLE_DOMAIN;
}

/*!\brief Native providers publish an opaque domain only when they can prove it. */
class IExternalImageDeviceDomainProvider
{
public:
  virtual ~IExternalImageDeviceDomainProvider() = default;
  [[nodiscard]] virtual ExternalImageDeviceDomainIdentity DeviceDomain() const = 0;
};

} // namespace KODI::VIDEO::LIBPLACEBO
