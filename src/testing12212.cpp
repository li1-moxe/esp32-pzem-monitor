#include <Arduino.h>
#include <Preferences.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>
#include <PZEM004Tv30.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <Wire.h>
#include <RTClib.h>
#include <esp_timer.h>
#include <esp_system.h>
#include "history.h"
#include "relay.h"

// ==================== ПИНЫ ====================
#define PZEM_RX_PIN       16   // RX для PZEM (принимает от датчика)
#define PZEM_TX_PIN       17   // TX для PZEM (отправляет датчику)
#define TEMP_SENSOR_PIN   4    // DS18B20
#define RELAY_PIN         5    // Реле
#define BUTTON_PIN        6    // Тактовая кнопка (физическая)
#define I2C_SDA           8    // SDA для RTC
#define I2C_SCL           9    // SCL для RTC

// ==================== BLE ====================
#define DEVICE_NAME "ESP32-PZEM"
#define SERVICE_UUID        "6e400001-b5a3-f393-e0a9-e50e24dcca9e"
#define CHAR_TX_UUID        "6e400002-b5a3-f393-e0a9-e50e24dcca9e"  // ESP → Телефон (notify)
#define CHAR_RX_UUID        "6e400003-b5a3-f393-e0a9-e50e24dcca9e"  // Телефон → ESP (write)

BLEServer* pServer = NULL;
BLECharacteristic* pTxCharacteristic = NULL;
BLECharacteristic* pRxCharacteristic = NULL;
BLE2902* subscription = nullptr;
volatile bool deviceConnected = false;
QueueHandle_t commands;

// ==================== ДАТЧИКИ ====================
PZEM004Tv30 pzem(Serial2, PZEM_RX_PIN, PZEM_TX_PIN);
OneWire oneWire(TEMP_SENSOR_PIN);
DallasTemperature sensors(&oneWire);
RTC_DS3231 rtc;

// ==================== РЕЛЕ И КНОПКА ====================
RelayControl relay;
Preferences prefs;
bool storageReady = false;
float voltage = NAN, current = NAN;
uint32_t lastPoll = 0;
#define BUTTON_DEBOUNCE_MS 50      // Антидребезг кнопки

SampleHistory history;
uint64_t bootId;
volatile uint32_t connectionEpoch = 0;

class MyServerCallbacks : public BLEServerCallbacks {
  void onConnect(BLEServer*) override {
    ++connectionEpoch;
    deviceConnected = true;
  }

  void onDisconnect(BLEServer* server) override {
    deviceConnected = false;
    subscription->setNotifications(false);
    xQueueReset(commands);
    server->startAdvertising();
  }
};

class MyRxCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic* characteristic) override {
    Command command = parseCommand(characteristic->getValue());
    if (command.action == INVALID_COMMAND) return;
    xQueueSend(commands, &command, 0);
  }
};

bool subscribed() {
  return deviceConnected && subscription->getNotifications();
}

void reportRelay(bool resetReply = false) {
  if (!subscribed()) return;
  uint8_t frame[13];
  relay.encode(frame, resetReply);
  pTxCharacteristic->setValue(frame, sizeof(frame));
  pTxCharacteristic->notify();
}

void driveRelay() {
  digitalWrite(RELAY_PIN, relayHigh(relay.closed) ? HIGH : LOW);
}

// Only the Arduino loop reads the PZEM, writes flash or drives GPIO.
void checkLimits() {
  relay.check(current, voltage, storageReady);
  driveRelay();
}

void pollMeter() {
  lastPoll = millis();
  voltage = pzem.voltage();
  current = isfinite(voltage) ? pzem.current() : NAN;
  checkLimits();
}

void requestRelay(bool close) {
  if (close) pollMeter();
  relay.request(close);
  driveRelay();
  reportRelay();
}

void saveLimit(const Command &cmd) {
  bool isCurrent = cmd.action == SET_CURRENT;
  uint32_t &limit = isCurrent ? relay.ma : relay.cv;
  if (!storageReady || limit == cmd.value) return;
  const char *key = isCurrent ? "ma" : "cv";
  if (prefs.putUInt(key, cmd.value) == sizeof(uint32_t)) {
    limit = cmd.value;
  } else {
    storageReady = false;
  }
  checkLimits();  // A lower threshold applies to the latest measurement immediately.
}

// ==================== ОБРАБОТКА ФИЗИЧЕСКОЙ КНОПКИ ====================
void handleButton() {
  static int last = HIGH, stable = HIGH;
  static uint32_t changed = 0;
  int level = digitalRead(BUTTON_PIN);
  if (level != last) {
    last = level;
    changed = millis();
  }
  if (level != stable && millis() - changed >= BUTTON_DEBOUNCE_MS) {
    stable = level;
    if (stable == LOW) {
      requestRelay(!relay.closed);
    }
  }
}

// ==================== SETUP ====================
void setup() {
  pinMode(RELAY_PIN, OUTPUT);
  driveRelay();
  Serial.begin(115200);
  delay(1000);
  Serial.println("\n=== ESP32-PZEM Запуск ===");

  // --- Инициализация пинов ---
  storageReady = prefs.begin("pzem-limits", false);
  if (storageReady) {
    if (prefs.isKey("ma")) relay.ma = prefs.getUInt("ma", UINT32_MAX);
    if (prefs.isKey("cv")) relay.cv = prefs.getUInt("cv", UINT32_MAX);
    if (relay.ma > MAX_MA || relay.cv > MAX_CV) {
      relay.ma = relay.cv = 0;
      storageReady = false;
    }
  }
  checkLimits();

  pinMode(BUTTON_PIN, INPUT_PULLUP);

  // --- DS18B20 ---
  sensors.begin();
  sensors.setWaitForConversion(false);
  sensors.requestTemperatures();
  Serial.println("DS18B20 инициализирован");

  // --- RTC (I2C) ---
  Wire.begin(I2C_SDA, I2C_SCL);
  if (!rtc.begin()) {
    Serial.println("RTC не найден! Проверьте подключение SDA8/SCL9");
  } else {
    Serial.println("RTC инициализирован");
    // Если время не установлено, раскомментируйте следующую строку:
    // rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
  }

  // --- PZEM ---
  Serial.println("Инициализация PZEM...");
  // PZEM инициализируется автоматически при первом чтении

  // --- BLE ---
  commands = xQueueCreate(8, sizeof(Command));
  if (!commands) return;
  BLEDevice::init(DEVICE_NAME);
  bootId = (uint64_t(esp_random()) << 32) | esp_random();
  pServer = BLEDevice::createServer();
  pServer->setCallbacks(new MyServerCallbacks());

  BLEService* pService = pServer->createService(SERVICE_UUID);

  // Характеристика для отправки данных (ESP → Телефон)
  pTxCharacteristic = pService->createCharacteristic(
    CHAR_TX_UUID,
    BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY
  );
  subscription = new BLE2902();
  pTxCharacteristic->addDescriptor(subscription);

  // Характеристика для приема команд (Телефон → ESP)
  pRxCharacteristic = pService->createCharacteristic(
    CHAR_RX_UUID,
    BLECharacteristic::PROPERTY_WRITE
  );
  pRxCharacteristic->setCallbacks(new MyRxCallbacks());

  pService->start();

  BLEAdvertising* pAdvertising = BLEDevice::getAdvertising();
  pAdvertising->addServiceUUID(SERVICE_UUID);
  pAdvertising->setScanResponse(true);
  pAdvertising->start();

  Serial.println("ESP32-PZEM запущена. Ожидание подключения...");
}

// ==================== LOOP ====================
void loop() {
  handleButton();
  Command cmd;
  if (deviceConnected && xQueueReceive(commands, &cmd, 0) == pdTRUE) {
    if (cmd.action == OPEN_CIRCUIT || cmd.action == CLOSE_CIRCUIT) {
      if (cmd.action == CLOSE_CIRCUIT && relay.trip != LIMITS_CLEAR) {
        reportRelay();
      } else {
        requestRelay(cmd.action == CLOSE_CIRCUIT);
      }
    } else if (cmd.action == RESET_TRIP) {
      if (!relay.closed) {
        pollMeter();
        relay.resetTrip();
      }
      reportRelay(true);
    } else {
      if (cmd.action == SET_CURRENT || cmd.action == SET_VOLTAGE) saveLimit(cmd);
      reportRelay();
    }
  }

  // Local cutoff runs independently of the phone and six-second chart cadence.
  if (millis() - lastPoll >= 300) {
    Reason previous = relay.blocked;
    pollMeter();
    if (previous != relay.blocked) reportRelay();
  }

  static uint32_t lastSample = 0;
  static bool converting = false;
  static uint32_t conversionStarted = 0;
  if (!converting && millis() - lastSample >= 5250) {
    sensors.requestTemperatures();
    conversionStarted = millis();
    converting = true;
  }
  if (converting && millis() - conversionStarted >= 750) {
    converting = false;
    lastSample = uint32_t(esp_timer_get_time() / 1000);
    Sample sample = {lastSample, voltage, current, pzem.power(),
                     sensors.getTempCByIndex(0), pzem.energy()};
    history.append(sample);
  }

  // CCCD can remain enabled while Android suspends the receiver. Each new
  // connection gets a fresh snapshot, even after a very fast reconnect.
  static bool streaming = false;
  static uint32_t epoch = 0, lastNotify = 0;
  if (!subscribed()) {
    streaming = false;
  } else if (!streaming || epoch != connectionEpoch) {
    epoch = connectionEpoch;
    streaming = true;
    history.subscribe();
    lastNotify = millis();
  } else if (millis() - lastNotify >= 60) {
    lastNotify = millis();
    uint8_t frame[20];
    unsigned size = history.next(bootId, esp_timer_get_time() / 1000, frame);
    if (size) {
      pTxCharacteristic->setValue(frame, size);
      pTxCharacteristic->notify();
    }
  }
  delay(5);
}
