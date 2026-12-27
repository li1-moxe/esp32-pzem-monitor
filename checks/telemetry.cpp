#include "telemetry.h"
#include "relay.h"
#include <cassert>
#include <cstring>

int main() {
  assert(parseCommand("STATUS").action == QUERY_RELAY);
  assert(parseCommand("RELAY_OFF").action == OPEN_CIRCUIT);
  assert(parseCommand("RELAY_ON").action == CLOSE_CIRCUIT);
  assert(parseCommand("RELAY_TOGGLE").action == INVALID_COMMAND);
  assert(parseCommand(std::string("RELAY_ON\0?", 10)).action == INVALID_COMMAND);
  assert(parseCommand("").action == INVALID_COMMAND);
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

  assert(!relayHigh(false) && relayHigh(true));
  for (auto bad : {"I:", "I:0", "V:-1", "I:100001", "V:26001", "V:12.3", "V:123456789"})
    assert(parseCommand(bad).action == INVALID_COMMAND);
  Command i = parseCommand("I:1234"), v = parseCommand("V:25000");
  assert(i.action == SET_CURRENT && i.value == 1234);
  assert(v.action == SET_VOLTAGE && v.value == 25000);
  RelayControl r;
  assert(!r.closed);
  r.ma = i.value;
  r.cv = v.value;
  r.check(1.234f, 250, true);
  r.request(true);
  assert(r.closed);
  r.check(1.235f, 240, true);
  assert(!r.closed && r.trip == OVER_CURRENT);
  r.request(true);
  assert(!r.closed);
  r.check(0, 230, true);
  assert(!r.closed && r.blocked == LIMITS_CLEAR && r.trip == OVER_CURRENT);
  uint8_t status[13];
  r.encode(status);
  const uint8_t reply[] = {'R','4',0,0,1,0xd2,4,0,0,0xa8,0x61,0,0};
  assert(!memcmp(status, reply, sizeof(status)));
  r.request(true);
  assert(r.closed && r.trip == LIMITS_CLEAR);
  r.check(0, 250.01f, true);
  assert(!r.closed && r.trip == OVER_VOLTAGE);
  r.check(0, NAN, true);
  r.request(true);
  assert(!r.closed && r.blocked == NO_SENSOR);
  r.check(0, 220, true);
  r.request(true);
  r.check(NAN, 220, true);
  assert(!r.closed && r.trip == NO_SENSOR);
  r.check(0, 220, false);
  r.request(true);
  assert(!r.closed && r.blocked == STORAGE_ERROR);
}
