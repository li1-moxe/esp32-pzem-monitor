#pragma once

#include <string>

enum Command { QUERY_RELAY, OPEN_CIRCUIT, CLOSE_CIRCUIT, INVALID_COMMAND };

// Only accept complete, explicit commands. Never toggle on a repeated write.
inline Command parseCommand(const std::string &value) {
  if (value == "STATUS") return QUERY_RELAY;
  if (value == "RELAY_OFF") return OPEN_CIRCUIT;
  if (value == "RELAY_ON") return CLOSE_CIRCUIT;
  return INVALID_COMMAND;
}
