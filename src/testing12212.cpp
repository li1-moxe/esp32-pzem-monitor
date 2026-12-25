#include <Arduino.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>
#include <PZEM004Tv30.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <Wire.h>
#include <RTClib.h>
#include "telemetry.h"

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
enum Command { QUERY_RELAY, OPEN_CIRCUIT };
QueueHandle_t commands;

// ==================== ДАТЧИКИ ====================
PZEM004Tv30 pzem(Serial2, PZEM_RX_PIN, PZEM_TX_PIN);
OneWire oneWire(TEMP_SENSOR_PIN);
DallasTemperature sensors(&oneWire);
RTC_DS3231 rtc;

// ==================== РЕЛЕ И КНОПКА ====================
bool relayState = false;           // false = выключено, true = включено
#define RELAY_ACTIVE_LOW true      // Если реле активизируется по LOW (как у большинства модулей)
#define BUTTON_DEBOUNCE_MS 50      // Антидребезг кнопки

constexpr unsigned HISTORY_SIZE = 20;
Sample pending[HISTORY_SIZE];
unsigned head = 0, count = 0;

class MyServerCallbacks : public BLEServerCallbacks {
  void onConnect(BLEServer*) override {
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
    String value = characteristic->getValue().c_str();
    value.trim();
    Command command;
    // COM-NO: Bluetooth may only de-energize the coil. Closing is local.
    if (value == "STATUS") command = QUERY_RELAY;
    else if (value == "RELAY_OFF") command = OPEN_CIRCUIT;
    else return;
    xQueueSend(commands, &command, 0);
  }
};

bool subscribed() {
  return deviceConnected && subscription->getNotifications();
}

void reportRelay() {
  if (!subscribed()) return;
  pTxCharacteristic->setValue(relayState ? "RELAY:ON" : "RELAY:OFF");
  pTxCharacteristic->notify();
}

// ==================== УПРАВЛЕНИЕ РЕЛЕ ====================
void setRelay(bool state) {
  relayState = state;
  if (RELAY_ACTIVE_LOW) {
    digitalWrite(RELAY_PIN, state ? LOW : HIGH);
  } else {
    digitalWrite(RELAY_PIN, state ? HIGH : LOW);
  }
  Serial.printf("Реле: %s\n", state ? "ВКЛ" : "ВЫКЛ");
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
      setRelay(!relayState);
      reportRelay();
    }
  }
}

// ==================== SETUP ====================
void setup() {
  digitalWrite(RELAY_PIN, RELAY_ACTIVE_LOW ? HIGH : LOW);
  pinMode(RELAY_PIN, OUTPUT);
  Serial.begin(115200);
  delay(1000);
  Serial.println("\n=== ESP32-PZEM Запуск ===");

  // --- Инициализация пинов ---
  setRelay(false);  // Реле выключено при старте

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
    if (cmd == OPEN_CIRCUIT) setRelay(false);
    reportRelay();
  }

  static uint32_t lastSample = 0, lastNotify = 0;
  static bool converting = false;
  static uint32_t conversionStarted = 0;
  if (!converting && millis() - lastSample >= 5250) {
    sensors.requestTemperatures();
    conversionStarted = millis();
    converting = true;
  }
  if (converting && millis() - conversionStarted >= 750) {
    converting = false;
    lastSample = millis();
    Sample sample = {lastSample, pzem.voltage(), pzem.current(), pzem.power(),
                     sensors.getTempCByIndex(0), pzem.energy()};
    pending[head] = sample;
    head = (head + 1) % HISTORY_SIZE;
    if (count < HISTORY_SIZE) ++count;
  }

  // Wait for CCCD subscription. Never block the BLE connection callback.
  if (count && subscribed() && millis() - lastNotify >= 120) {
    lastNotify = millis();
    uint8_t frame[20];
    encodeSample(pending[(head + HISTORY_SIZE - count) % HISTORY_SIZE], lastNotify, frame);
    pTxCharacteristic->setValue(frame, sizeof(frame));
    pTxCharacteristic->notify();
    --count;
  }
  delay(5);
}
