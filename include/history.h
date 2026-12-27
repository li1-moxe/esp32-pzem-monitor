#pragma once

#include "telemetry.h"

// The ring belongs to loop(). Notifications advance a reader, never erase data.
class SampleHistory {
 public:
  static constexpr uint32_t capacity = 64;

  void append(const Sample &sample) {
    samples[written % capacity] = sample;
    ++written;
    if (length < capacity) ++length;
  }

  void subscribe() { needHeader = true; }

  // At most one ATT payload per call. New samples during replay follow E5.
  unsigned next(uint64_t boot, uint64_t now, uint8_t (&out)[20]) {
    if (needHeader || written - cursor > capacity) {
      cursor = written - length;
      boundary = written;
      replaying = true;
      needHeader = false;
      out[0] = 'H'; out[1] = '5';
      putLE(out + 2, boot, 8);
      putLE(out + 10, now, 8);
      putLE(out + 18, length, 2);
      return 20;
    }
    if (replaying && cursor == boundary) {
      replaying = false;
      out[0] = 'E'; out[1] = '5';
      return 2;
    }
    if (cursor == written) return 0;
    const Sample &sample = samples[cursor++ % capacity];
    encodeSample(sample, out);
    return 20;
  }

 private:
  Sample samples[capacity];
  uint32_t written = 0, length = 0, cursor = 0, boundary = 0;
  bool needHeader = true, replaying = false;
};
