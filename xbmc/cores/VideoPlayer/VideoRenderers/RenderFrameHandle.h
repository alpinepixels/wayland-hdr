#pragma once

#include <cstdint>
#include <string>

struct RenderFrameHandle
{
  int index{-1};

  // 64-bit ownership incarnation for this slot. Zero is reserved for invalid
  // or special handles and must never identify an allocated frame lifetime.
  // Ownership identity is the exact (index, generation) tuple; generation
  // must never be narrowed to a slot-sized or 32-bit type.
  uint64_t generation{0};

  static RenderFrameHandle ReservedPresentation()
  {
    return {-1, 0};
  }

  bool QueueIndexValid(int queueSize) const
  {
    return index >= 0 && index < queueSize;
  }

  bool HasGeneration() const
  {
    return generation != 0;
  }

  bool IsReservedPresentation() const
  {
    return index < 0 && generation == 0;
  }

  bool operator==(const RenderFrameHandle& other) const
  {
    return index == other.index && generation == other.generation;
  }

  bool operator!=(const RenderFrameHandle& other) const
  {
    return !(*this == other);
  }

  std::string ToString() const;
};
