#pragma once
#include <chrono>
#include <cstdint>

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <x86intrin.h>
#endif
#define OBR_HAVE_RDTSC 1
#else
#define OBR_HAVE_RDTSC 0
#endif

namespace obr {

// The fences keep the timed work from drifting outside the two reads.
inline uint64_t ticks_begin() {
#if OBR_HAVE_RDTSC
  _mm_lfence();
  uint64_t t = __rdtsc();
  _mm_lfence();
  return t;
#else
  return static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
#endif
}

inline uint64_t ticks_end() {
#if OBR_HAVE_RDTSC
  unsigned aux;
  uint64_t t = __rdtscp(&aux);
  _mm_lfence();
  return t;
#else
  return static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
#endif
}

}  // namespace obr
