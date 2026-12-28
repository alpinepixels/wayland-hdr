/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "EventPacket.h"

#include "Socket.h"
#include "utils/log.h"

#include <cstring>

using namespace EVENTPACKET;

/************************************************************************/
/* CEventPacket                                                         */
/************************************************************************/
bool CEventPacket::Parse(int datasize, const void *data)
{
  const auto* buf = static_cast<const unsigned char*>(data);
  if (datasize < HEADER_SIZE || datasize > PACKET_SIZE)
    return false;

  // check signature
  if (memcmp(data, (const void*)HEADER_SIG, HEADER_SIG_LENGTH) != 0)
    return false;

  buf += HEADER_SIG_LENGTH;

  // extract protocol version
  m_cMajVer = (*buf++);
  m_cMinVer = (*buf++);

  if (m_cMajVer != 2 && m_cMinVer != 0)
    return false;

  // get packet type
  uint16_t wire16;
  std::memcpy(&wire16, buf, sizeof(wire16));
  const uint16_t packetType = ntohs(wire16);
  if (packetType < PT_HELO || packetType >= PT_LAST)
    return false;
  m_eType = static_cast<PacketType>(packetType);

  // get packet sequence id
  buf += 2;
  uint32_t wire32;
  std::memcpy(&wire32, buf, sizeof(wire32));
  m_iSeq = ntohl(wire32);

  // get total message length
  buf += 4;
  std::memcpy(&wire32, buf, sizeof(wire32));
  m_iTotalPackets = ntohl(wire32);

  // get payload size
  buf += 4;
  std::memcpy(&wire16, buf, sizeof(wire16));
  const uint16_t payloadSize = ntohs(wire16);

  if ((payloadSize + HEADER_SIZE) != static_cast<uint16_t>(datasize))
    return false;

  // get the client's token
  buf += 2;
  std::memcpy(&wire32, buf, sizeof(wire32));
  m_iClientToken = ntohl(wire32);

  buf += 4;

  // get payload
  if (payloadSize > 0)
  {
    // forward past reserved bytes
    buf += 10;

    m_pPayload = std::vector<uint8_t>(buf, buf + payloadSize);
  }
  m_bValid = true;
  return true;
}

void CEventPacket::SetPayload(std::vector<uint8_t> payload)
{
  m_pPayload = std::move(payload);
}
