#pragma once

#include <string>
#include "telemetry.h"

enum Action { QUERY_RELAY, OPEN_CIRCUIT, CLOSE_CIRCUIT, SET_CURRENT, SET_VOLTAGE, RESET_TRIP, INVALID_COMMAND };
struct Command {
  Action action;
  uint32_t value;
};

constexpr uint32_t MAX_MA = 100000;
constexpr uint32_t MAX_CV = 26000;

// Logical closed = HIGH on this assembly. Keep startup and all controls identical.
inline bool relayHigh(bool closed) { return closed; }

inline Command parseCommand(const std::string &value) {
  if (value == "STATUS") return {QUERY_RELAY, 0};
  if (value == "RESET_TRIP") return {RESET_TRIP, 0};
  if (value == "RELAY_OFF") return {OPEN_CIRCUIT, 0};
  if (value == "RELAY_ON") return {CLOSE_CIRCUIT, 0};
  if (value.size() >= 3 && value.size() <= 8 && value[1] == ':' &&
      (value[0] == 'I' || value[0] == 'V')) {
    uint32_t n = 0;
    for (size_t i = 2; i < value.size(); ++i) {
      if (value[i] < '0' || value[i] > '9') return {INVALID_COMMAND, 0};
      n = n * 10 + (value[i] - '0');
    }
    bool current = value[0] == 'I';
    if (n > 0 && n <= (current ? MAX_MA : MAX_CV))
      return {current ? SET_CURRENT : SET_VOLTAGE, n};
  }
  return {INVALID_COMMAND, 0};
}

enum Reason : uint8_t { LIMITS_CLEAR = 0, OVER_CURRENT, OVER_VOLTAGE, NO_SENSOR, STORAGE_ERROR };

struct RelayControl {
  uint32_t ma = 0, cv = 0;  // unset until explicitly configured
  bool closed = false;
  Reason blocked = LIMITS_CLEAR, trip = LIMITS_CLEAR;

  void check(float current, float voltage, bool storageReady) {
    Reason reason = LIMITS_CLEAR;
    if (!storageReady) reason = STORAGE_ERROR;
    else if ((ma && (!isfinite(current) || current < 0)) ||
             (cv && (!isfinite(voltage) || voltage < 0))) reason = NO_SENSOR;
    else if (ma && scaled(current, 1000) > ma) reason = OVER_CURRENT;
    else if (cv && scaled(voltage, 100) > cv) reason = OVER_VOLTAGE;
    blocked = reason;
    if (closed && blocked != LIMITS_CLEAR) {
      closed = false;
      trip = reason;
    }
  }

  void request(bool close) {
    closed = close && blocked == LIMITS_CLEAR;
    if (closed) trip = LIMITS_CLEAR;
  }

  // Only clear a past trip. The output, protection and limits never change here.
  void resetTrip() {
    if (!closed && blocked == LIMITS_CLEAR) trip = LIMITS_CLEAR;
  }

  void encode(uint8_t (&out)[13], bool resetReply = false) const {
    out[0] = resetReply ? 'A' : 'R';
    out[1] = resetReply ? '6' : '4';
    out[2] = closed;
    out[3] = blocked; out[4] = trip;
    putLE(out + 5, ma, 4);
    putLE(out + 9, cv, 4);
  }
};
