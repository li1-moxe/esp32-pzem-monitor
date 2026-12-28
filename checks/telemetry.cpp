#include "history.h"
#include "relay.h"
#include <cassert>
#include <cstring>

int main() {
  assert(parseCommand("STATUS").action == QUERY_RELAY);
  assert(parseCommand("RESET_TRIP").action == RESET_TRIP);
  assert(parseCommand("RESET_TRIP:1").action == INVALID_COMMAND);
  assert(parseCommand("RESET").action == INVALID_COMMAND);
  assert(parseCommand("RELAY_OFF").action == OPEN_CIRCUIT);
  assert(parseCommand("RELAY_ON").action == CLOSE_CIRCUIT);
  assert(parseCommand("RELAY_TOGGLE").action == INVALID_COMMAND);
  assert(parseCommand(std::string("RELAY_ON\0?", 10)).action == INVALID_COMMAND);
  assert(parseCommand("").action == INVALID_COMMAND);
  uint8_t data[20];
  Sample sample{1234, 230.5f, 1.234f, 275.4f, -5.2f, 123.456f};
  encodeSample(sample, data);
  const uint8_t expected[] = {0x50,0x35,0xd2,0x04,0,0,0x0a,0x5a,0xd2,0x04,0,
                              0xc2,0x0a,0,0xcc,0xff,0x40,0xe2,0x01,0};
  assert(memcmp(data, expected, sizeof(data)) == 0);
  encodeSample({UINT32_MAX - 100, NAN, NAN, NAN, -127.f, NAN}, data);
  assert(data[2] == 155 && data[3] == 255);
  for (int i = 6; i < 20; ++i)
    assert(data[i] == (i == 14 ? 0 : i == 15 ? 0x80 : 0xff));

  SampleHistory history;
  const uint64_t boot = 0x1122334455667788ULL;
  const uint64_t now = 0x100000055ULL;
  assert(history.next(boot, now, data) == 20 && data[0] == 'H' && data[18] == 0);
  assert(history.next(boot, now, data) == 2 && data[0] == 'E');
  for (uint32_t i = 1; i <= 80; ++i) {
    sample.takenAt = i;
    history.append(sample);
    assert(history.next(boot, now, data) == 20 && data[0] == 'P');
  }
  history.subscribe();
  assert(history.next(boot, now, data) == 20);
  const uint8_t header[] = {'H','5',0x88,0x77,0x66,0x55,0x44,0x33,0x22,0x11,
                            0x55,0,0,0,1,0,0,0,64,0};
  assert(!memcmp(data, header, sizeof(header)));
  for (int i = 17; i <= 80; ++i) {
    assert(history.next(boot, now, data) == 20 && data[0] == 'P' && data[2] == i);
    if (i == 20) {
      sample.takenAt = 81;
      history.append(sample);
    }
  }
  assert(history.next(boot, now, data) == 2 && data[0] == 'E');
  assert(history.next(boot, now, data) == 20 && data[2] == 81);
  assert(history.next(boot, now, data) == 0);
  history.subscribe();
  assert(history.next(boot, now, data) == 20 && data[0] == 'H');
  assert(history.next(boot, now, data) == 20 && data[2] == 18);
  history.subscribe();
  assert(history.next(boot, now, data) == 20 && data[0] == 'H');
  assert(history.next(boot, now, data) == 20 && data[2] == 18);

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

  // Loss of the meter after an overcurrent must keep both the trip and the lock.
  RelayControl u;
  u.ma = 100;
  u.cv = 24500;
  u.check(0, 230, true);
  u.request(true);
  u.resetTrip();
  assert(u.closed);
  u.check(0.24f, 230, true);
  assert(!u.closed && u.trip == OVER_CURRENT);
  for (auto reason : {OVER_CURRENT, NO_SENSOR, OVER_VOLTAGE, STORAGE_ERROR}) {
    if (reason == NO_SENSOR) u.check(NAN, NAN, true);
    if (reason == OVER_VOLTAGE) u.check(0, 250, true);
    if (reason == STORAGE_ERROR) u.check(0, 230, false);
    u.resetTrip();
    assert(!u.closed && u.trip == OVER_CURRENT && u.blocked == reason);
    u.request(true);
    assert(!u.closed && u.ma == 100 && u.cv == 24500);
  }
  u.check(0, 230, true);
  u.resetTrip();
  u.resetTrip();
  u.encode(status, true);
  const uint8_t ack[] = {'A','6',0,0,0,100,0,0,0,0xb4,0x5f,0,0};
  assert(!memcmp(status, ack, sizeof(status)));
  assert(!u.closed && !u.blocked && !u.trip);
  u.request(true);
  assert(u.closed);
  u.check(0, 250, true);
  u.resetTrip();
  assert(!u.closed && u.trip == OVER_VOLTAGE);
}
