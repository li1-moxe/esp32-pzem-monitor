#pragma once

#include <stdint.h>
#include <math.h>

// P5 fits one ATT notification even with the default MTU of 23.
struct Sample {
  uint32_t takenAt;
  float voltage, current, power, temperature, energy;
};

inline void putLE(uint8_t *out, uint64_t value, unsigned size) {
  while (size--) {
    *out++ = value & 0xff;
    value >>= 8;
  }
}

inline uint32_t scaled(float value, float scale) {
  return isfinite(value) && value >= 0 ? (uint32_t)lroundf(value * scale) : UINT32_MAX;
}

inline void encodeSample(const Sample &sample, uint8_t (&out)[20]) {
  out[0] = 'P';
  out[1] = '5';
  putLE(out + 2, sample.takenAt, 4);                  // uptime, ms (low 32 bits)
  putLE(out + 6, scaled(sample.voltage, 100), 2);    // 0.01 V
  putLE(out + 8, scaled(sample.current, 1000), 3);   // mA
  putLE(out + 11, scaled(sample.power, 10), 3);      // 0.1 W
  float t = sample.temperature;
  putLE(out + 14, (t >= -55 && t <= 125) ? lroundf(t * 10) : INT16_MIN, 2);
  putLE(out + 16, scaled(sample.energy, 1000), 4);   // Wh
}
