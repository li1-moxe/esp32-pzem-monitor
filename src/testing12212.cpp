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
bool deviceConnected = false;

// ==================== ДАТЧИКИ ====================
PZEM004Tv30 pzem(Serial2, PZEM_RX_PIN, PZEM_TX_PIN);
OneWire oneWire(TEMP_SENSOR_PIN);
DallasTemperature sensors(&oneWire);
RTC_DS3231 rtc;

// ==================== РЕЛЕ И КНОПКА ====================
bool relayState = false;           // false = выключено, true = включено
#define RELAY_ACTIVE_LOW true      // Если реле активизируется по LOW (как у большинства модулей)
#define BUTTON_DEBOUNCE_MS 50      // Антидребезг кнопки

unsigned long lastButtonPress = 0;
bool lastButtonState = HIGH;       // INPUT_PULLUP → по умолчанию HIGH

// ==================== БУФЕР ДАННЫХ ====================
#define BUFFER_SIZE 20
String dataBuffer[BUFFER_SIZE];
int bufferIndex = 0;
int bufferCount = 0;

void addToBuffer(String data) {
  dataBuffer[bufferIndex] = data;
  bufferIndex = (bufferIndex + 1) % BUFFER_SIZE;
  if (bufferCount < BUFFER_SIZE) bufferCount++;
}

void setRelay(bool state);

// ==================== BLE КОЛЛБЭКИ ====================
class MyServerCallbacks : public BLEServerCallbacks {
  void onConnect(BLEServer* pServer) override {
    deviceConnected = true;
    Serial.println("Клиент подключён");
    
    // Отправляем буфер накопленных данных
    if (bufferCount > 0) {
      Serial.printf("Отправка буфера: %d записей\n", bufferCount);
      for (int i = 0; i < bufferCount; i++) {
        int idx = (bufferIndex - bufferCount + i + BUFFER_SIZE) % BUFFER_SIZE;
        pTxCharacteristic->setValue(dataBuffer[idx].c_str());
        pTxCharacteristic->notify();
        delay(100);
      }
      bufferCount = 0;
    }
  }

  void onDisconnect(BLEServer* pServer) override {
    deviceConnected = false;
    Serial.println("Клиент отключён");
    pServer->startAdvertising();
  }
};

// Коллбэк для получения команд с телефона (управление реле)
class MyRxCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic* pCharacteristic) override {
    String value = pCharacteristic->getValue().c_str();
    value.trim();
    Serial.println("Получено с телефона: " + value);
    
    if (value == "RELAY_ON") {
      setRelay(true);
    } else if (value == "RELAY_OFF") {
      setRelay(false);
    } else if (value == "RELAY_TOGGLE") {
      setRelay(!relayState);
    } else if (value == "STATUS") {
      // Отправить текущий статус
      String status = "RELAY:" + String(relayState ? "ON" : "OFF");
      pTxCharacteristic->setValue(status.c_str());
      pTxCharacteristic->notify();
    }
  }
};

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
  bool currentButtonState = digitalRead(BUTTON_PIN);
  
  // Детектируем нажатие (переход HIGH → LOW)
  if (currentButtonState == LOW && lastButtonState == HIGH) {
    if (millis() - lastButtonPress > BUTTON_DEBOUNCE_MS) {
      setRelay(!relayState);  // Переключаем реле
      lastButtonPress = millis();
    }
  }
  
  lastButtonState = currentButtonState;
}

// ==================== SETUP ====================
void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("\n=== ESP32-PZEM Запуск ===");

  // --- Инициализация пинов ---
  pinMode(RELAY_PIN, OUTPUT);
  setRelay(false);  // Реле выключено при старте
  
  pinMode(BUTTON_PIN, INPUT_PULLUP);

  // --- DS18B20 ---
  sensors.begin();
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
  BLEDevice::init(DEVICE_NAME);
  pServer = BLEDevice::createServer();
  pServer->setCallbacks(new MyServerCallbacks());

  BLEService* pService = pServer->createService(SERVICE_UUID);
  
  // Характеристика для отправки данных (ESP → Телефон)
  pTxCharacteristic = pService->createCharacteristic(
    CHAR_TX_UUID,
    BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY
  );
  pTxCharacteristic->addDescriptor(new BLE2902());
  
  // Характеристика для приема команд (Телефон → ESP)
  pRxCharacteristic = pService->createCharacteristic(
    CHAR_RX_UUID,
    BLECharacteristic::PROPERTY_WRITE
  );
  pRxCharacteristic->setCallbacks(new MyRxCallbacks());
  
  pService->start();

  BLEAdvertising* pAdvertising = BLEDevice::getAdvertising();
  pAdvertising->addServiceUUID(SERVICE_UUID);
  pAdvertising->start();

  Serial.println("ESP32-PZEM запущена. Ожидание подключения...");
}

// ==================== LOOP ====================
void loop() {
  // Обработка физической кнопки (каждый цикл)
  handleButton();

  // Отправка данных каждые 6 секунд
  static unsigned long lastSend = 0;
  const unsigned long INTERVAL = 6000;

  if (millis() - lastSend >= INTERVAL) {
    lastSend = millis();

    // --- Чтение PZEM (только напряжение и ток) ---
    float voltage = pzem.voltage();
    float current = pzem.current();
    
    // Проверка на ошибку чтения PZEM
    if (isnan(voltage) || isnan(current)) {
      Serial.println("Ошибка чтения PZEM!");
      voltage = 0.0;
      current = 0.0;
    }

    // --- Чтение температуры DS18B20 ---
    sensors.requestTemperatures();
    float temperature = sensors.getTempCByIndex(0);
    if (isnan(temperature) || temperature == -127.0) {
      Serial.println("Ошибка чтения DS18B20!");
      temperature = 0.0;
    }

    // --- Время работы (uptime) в секундах ---
    unsigned long uptime = millis() / 1000;

    // --- Формирование payload ---
    // Формат: voltage,current,temperature,uptime
    // Разделитель — запятая ВНУТРИ кавычек, без пробелов!
    String payload = String(voltage, 2) + "," +
                     String(current, 3) + "," +
                     String(temperature, 1) + "," +
                     String(uptime);

    Serial.println("Данные: " + payload);

    // --- Отправка через BLE ---
    if (deviceConnected) {
      pTxCharacteristic->setValue(payload.c_str());
      pTxCharacteristic->notify();
    } else {
      Serial.println("Нет клиента, сохраняю в буфер");
      addToBuffer(payload);
    }
  }
}