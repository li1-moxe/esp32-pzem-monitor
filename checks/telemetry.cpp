#include "telemetry.h"
#include "relay.h"
#include <cassert>
#include <cstring>

int main() {
  assert(parseCommand("STATUS") == QUERY_RELAY);
  assert(parseCommand("RELAY_OFF") == OPEN_CIRCUIT);
  assert(parseCommand("RELAY_ON") == CLOSE_CIRCUIT);
  assert(parseCommand("RELAY_TOGGLE") == INVALID_COMMAND);
  assert(parseCommand(std::string("RELAY_ON\0?", 10)) == INVALID_COMMAND);
  assert(parseCommand("") == INVALID_COMMAND);
  uint8_t data[20];
  Sample sample{1234, 230.5f, 1.234f, 275.4f, -5.2f, 123.456f};
  encodeSample(sample, 7234, data);
  const uint8_t expected[] = {0x50,0x33,0x70,0x17,0,0,0x0a,0x5a,0xd2,0x04,0,
                              0xc2,0x0a,0,0xcc,0xff,0x40,0xe2,0x01,0};
  assert(memcmp(data, expected, sizeof(data)) == 0);
  encodeSample({UINT32_MAX - 100, NAN, NAN, NAN, -127.f, NAN}, 99, data);
  assert(data[2] == 200 && data[3] == 0);
  for (int i = 6; i < 20; ++i)
    assert(data[i] == (i == 14 ? 0 : i == 15 ? 0x80 : 0xff));
}
