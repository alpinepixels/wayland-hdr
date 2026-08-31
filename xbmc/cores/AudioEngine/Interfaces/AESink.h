/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/AudioEngine/Interfaces/AE.h" // for typedef's used in derived classes
#include "cores/AudioEngine/Utils/AEAudioFormat.h"
#include "cores/AudioEngine/Utils/AEUtil.h"

#include <stdint.h>
#include <string>

class CEvent;

enum class AESinkTopologyStatus
{
  NOT_APPLICABLE,
  CURRENT,
  REPLACED,
  TRANSITIONING,
  LOST,
};

enum class AESinkTransportStatus
{
  // Frames crossed directly into a backend whose TryAddPackets() completion
  // itself constitutes the sink's physical acceptance boundary.
  ACCEPTED,

  // A physical backend accepted only a prefix of the attempted frames.
  PARTIAL,

  // A6.5_RT02B2A_PREPARED_SEMANTICS
  //
  // Frames were copied into sink-owned prepared transport but have NOT yet
  // crossed the backend's physical presentation boundary.
  //
  // acceptedFrames means "consumed from the caller into prepared ownership"
  // for this status only. Physical authority arrives separately through the
  // sink's physical cursor.
  PREPARED,

  WOULD_BLOCK,
  SINK_GONE,
  ERROR,
};

struct AESinkPreparedRange
{
  uint64_t epoch{0};
  uint64_t beginFrame{0};
  uint64_t endFrame{0};

  bool IsValid(unsigned int frames) const
  {
    return frames > 0 &&
           epoch > 0 &&
           endFrame > beginFrame &&
           endFrame - beginFrame == frames;
  }
};

struct AESinkPhysicalCursor
{
  uint64_t epoch{0};
  uint64_t submittedThroughFrame{0};

  bool IsValid() const
  {
    return epoch > 0;
  }
};

// A6.5_RT02B2B3_PHYSICAL_FRONTIER
//
// One coherent receiver-owned observation:
//
//   cursor
//       exact physical carrier prefix already submitted to the backend
//
//   delay
//       physical FIFO delay corresponding to that cursor boundary
//
// PREPARED-but-not-yet-physical transport must not be included in delay.
struct AESinkPhysicalTiming
{
  AESinkPhysicalCursor cursor{};
  AEDelayStatus delay{};

  bool IsValid() const
  {
    return cursor.IsValid() &&
           delay.IsValid();
  }
};


struct AESinkTransportResult
{
  AESinkTransportStatus status{AESinkTransportStatus::ERROR};

  // Number of frames consumed from the caller by this bounded attempt.
  //
  // For ACCEPTED/PARTIAL this is backend acceptance.
  // For PREPARED this is prepared-queue admission only.
  unsigned int acceptedFrames{0};

  // Valid only for PREPARED.
  AESinkPreparedRange preparedRange{};
};

class IAESink
{
public:
  /* return the name of this sync for logging */
  virtual const char *GetName() = 0;

  IAESink() = default;
  virtual ~IAESink() = default;

  /*
    The sink does NOT have to honour anything in the format struct or the device
    if however it does not honour what is requested, it MUST update device/format
    with what it does support.
  */
  virtual bool Initialize  (AEAudioFormat &format, std::string &device) = 0;

  /*
    Deinitialize the sink for destruction
  */
  virtual void Deinitialize() = 0;

  /*
    This method returns the total time in seconds of the cache.
  */
  virtual double GetCacheTotal() = 0;

  /*
    This method returns latency of hardware.
  */
  virtual double GetLatency() { return 0.0; }

  /*!
   * @brief Historical frame-count transport compatibility entry point.
   * @param data array of pointers to planes holding audio data
   * @param frames number of audio frames in data
   * @param offset offset in frames where audio data starts
   * @return number of frames consumed by the sink. New capacity-aware callers
   *         use TryAddPackets() so zero is never their only transport fact.
  */
  virtual unsigned int AddPackets(uint8_t **data, unsigned int frames, unsigned int offset) = 0;

  /*!
   * @brief Perform one bounded transport attempt.
   *
   * New asynchronous-capacity sinks override this method. The compatibility
   * implementation deliberately preserves the historical AddPackets contract
   * for unconverted sinks; those sinks are not made less safe by the PipeWire
   * migration.
   */
  virtual AESinkTransportResult TryAddPackets(uint8_t** data,
                                              unsigned int frames,
                                              unsigned int offset)
  {
    const unsigned int accepted = AddPackets(data, frames, offset);
    if (accepted > frames)
      return {AESinkTransportStatus::ERROR, accepted};
    if (accepted == 0)
      return {AESinkTransportStatus::WOULD_BLOCK, 0};
    if (accepted == frames)
      return {AESinkTransportStatus::ACCEPTED, accepted};
    return {AESinkTransportStatus::PARTIAL, accepted};
  }

  //! Optional actor-side recovery for an established sink after SINK_GONE.
  virtual bool RecoverFromSinkGone(std::string& deviceName) { return false; }

  //! Optional non-mutating topology classification for an established sink.
  virtual AESinkTopologyStatus ProbeTopology() { return AESinkTopologyStatus::NOT_APPLICABLE; }

  //! Optional event used by bounded-capacity sinks to wake their actor.
  virtual void SetTransportWakeup(CEvent* wakeup) {}

  // A6.5_RT02B2A_PREPARED_SEMANTICS
  //
  // Prepared-transport sinks publish physical progress independently from
  // caller admission. The default invalid cursor preserves the historical
  // synchronous contract for all unconverted sinks.
  virtual AESinkPhysicalCursor GetPhysicalCursor() const
  {
    return {};
  }

  // A6.5_RT02B2B3_PHYSICAL_FRONTIER
  //
  // Prepared-transport sinks may override this to return a cursor and
  // physical-only delay from one coherent backend observation.
  virtual AESinkPhysicalTiming GetPhysicalTiming()
  {
    return {};
  }

  /*!
   * @brief instruct the sink to add a pause
   * @param millis ms to pause
   */
  virtual void AddPause(unsigned int millis) {}

  /*!
   * @brief Return a timestamped status structure with delay and sink info
   * @param status structure filled with sink status
  */
  virtual void GetDelay(AEDelayStatus& status) = 0;

  /*
    A6_PHYSICAL_DISCARD

    Discard queued physical output without draining obsolete audio.

    This operation is for discontinuities such as seek/reset/stop where
    already queued presentation no longer owns the current timeline.

    Return true only when the backend performed the discard.
   */
  virtual bool Discard() { return false; }

  /*
    Drain the sink
   */
  virtual void Drain() {}

  /*
    Indicates if sink can handle volume control.
  */
  virtual bool HasVolume() { return false; }

  /*
    This method sets the volume control, volume ranges from 0.0 to 1.0.
  */
  virtual void SetVolume(float volume) {}
};
