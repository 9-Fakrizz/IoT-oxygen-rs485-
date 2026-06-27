#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>
#include <UniversalTelegramBot.h>
#include <OneWire.h>
#include <DallasTemperature.h>

// ==========================================
// WIFI, THINGSBOARD & TELEGRAM CONFIG
// ==========================================
#define WIFI_SSID "YOUR_WIFI_NAME"
#define WIFI_PASSWORD "YOUR_WIFI_PASSWORD"

#define TB_SERVER "demo.thingsboard.io" // หรือ IP Server ของคุณ
#define TB_TOKEN "YOUR_THINGSBOARD_TOKEN"

#define BOT_TOKEN "YOUR_TELEGRAM_BOT_TOKEN"
#define CHAT_ID "YOUR_CHAT_ID"

WiFiClient wifiClient;
PubSubClient tbClient(wifiClient);
WiFiClientSecure securedClient;
UniversalTelegramBot bot(BOT_TOKEN, securedClient);

// ==========================================
// PIN DEFINITIONS
// ==========================================
#define RELAY_1 19 // pH ต่ำ
#define RELAY_2 21 // pH สูง
#define RELAY_3 22 // O2 ต่ำ หรือ อุณหภูมิสูง
#define RELAY_4 23 // อุณหภูมิต่ำ

#define PH_PIN 34       // Analog Pin
#define ONE_WIRE_BUS 32 // Digital Pin
#define RS485_RX 17
#define RS485_TX 16

// ==========================================
// INSTANCES & TIMERS
// ==========================================
OneWire oneWire(ONE_WIRE_BUS);
DallasTemperature tempSensor(&oneWire);

unsigned long lastSensorRead = 0;
unsigned long lastRS485Poll = 0;
unsigned long lastTelemetrySend = 0;

// ป้องกัน Telegram Spam (หน่วงเวลา 5 นาที หรือ 300000 ms)
unsigned long lastAlertTime = 0;
const unsigned long alertCooldown = 300000; 

byte doSensorRequest[] = { 0x01, 0x03, 0x00, 0x00, 0x00, 0x06, 0xC5, 0xC8 };

// Global Variables สำหรับเก็บค่าเซ็นเซอร์
float currentPH = 7.0;
float currentTemp = 25.0;
float currentO2 = 5.0;
bool tempConnected = false;

// =========================================================
// CRC16 (Modbus)
// =========================================================
uint16_t CRC16(uint8_t *buf, int len) {
    uint16_t crc = 0xFFFF;
    for (int pos = 0; pos < len; pos++) {
        crc ^= (uint16_t)buf[pos];
        for (int i = 0; i < 8; i++) {
            if (crc & 0x0001) { crc >>= 1; crc ^= 0xA001; } 
            else { crc >>= 1; }
        }
    }
    crc = ((crc & 0x00FF) << 8) | ((crc & 0xFF00) >> 8);
    return crc;
}

// =========================================================
// Convert 4 bytes -> float
// =========================================================
float bytesToFloat(uint8_t *buf) {
    uint32_t value = ((uint32_t)buf[0] << 24) | ((uint32_t)buf[1] << 16) | ((uint32_t)buf[2] << 8) | (uint32_t)buf[3];
    float f;
    memcpy(&f, &value, sizeof(float));
    return f;
}

// =========================================================
// FUNCTIONS
// =========================================================
void connectWiFi() {
  Serial.print("Connecting to Wi-Fi...");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println(" Connected!");
  
  securedClient.setInsecure(); // สำหรับ Telegram
}

void reconnectThingsBoard() {
  while (!tbClient.connected()) {
    Serial.print("Connecting to ThingsBoard...");
    if (tbClient.connect("ESP32_Device", TB_TOKEN, NULL)) {
      Serial.println(" [DONE]");
    } else {
      Serial.print(" [FAILED] rc=");
      Serial.print(tbClient.state());
      Serial.println(" Retrying in 5 seconds.");
      delay(5000);
    }
  }
}

void sendTelegramAlert(String message) {
  unsigned long currentMillis = millis();
  if (currentMillis - lastAlertTime >= alertCooldown || lastAlertTime == 0) {
    bot.sendMessage(CHAT_ID, message, "");
    Serial.println("[TELEGRAM] Alert sent: " + message);
    lastAlertTime = currentMillis;
  }
}

void processLogicAndControl() {
  // 1. Logic pH
  if (currentPH < 7.0) {
    digitalWrite(RELAY_1, LOW); // ON
    digitalWrite(RELAY_2, HIGH); // OFF
    sendTelegramAlert("⚠️ แจ้งเตือน: ค่า pH ต่ำผิดปกติ (" + String(currentPH, 2) + ")");
  } 
  else if (currentPH > 8.0) {
    digitalWrite(RELAY_1, HIGH); // OFF
    digitalWrite(RELAY_2, LOW); // ON
    sendTelegramAlert("⚠️ แจ้งเตือน: ค่า pH สูงผิดปกติ (" + String(currentPH, 2) + ")");
  } 
  else {
    digitalWrite(RELAY_1, HIGH); // OFF
    digitalWrite(RELAY_2, HIGH); // OFF
  }

  // 2. Logic อุณหภูมิ และ O2 (Relay 3 ชนกัน)
  bool relay3_Condition = false;
  
  if (currentTemp < 27.0 && tempConnected) {
    digitalWrite(RELAY_4, LOW); // ON
    sendTelegramAlert("⚠️ แจ้งเตือน: อุณหภูมิน้ำต่ำเกินไป (" + String(currentTemp, 2) + " °C)");
  } else {
    digitalWrite(RELAY_4, HIGH); // OFF
  }

  if (currentTemp > 32.0 && tempConnected) {
    relay3_Condition = true;
    sendTelegramAlert("⚠️ แจ้งเตือน: อุณหภูมิน้ำสูงเกินไป (" + String(currentTemp, 2) + " °C)");
  }

  if (currentO2 < 4.0) {
    relay3_Condition = true;
    sendTelegramAlert("⚠️ แจ้งเตือน: ค่าออกซิเจนต่ำ (" + String(currentO2, 2) + " mg/L)");
  }

  // ประมวลผล Relay 3
  if (relay3_Condition) {
    digitalWrite(RELAY_3, LOW); // ON
  } else {
    digitalWrite(RELAY_3, HIGH); // OFF
  }
}

void setup() {
  Serial.begin(115200);
  
  pinMode(RELAY_1, OUTPUT); digitalWrite(RELAY_1, HIGH);
  pinMode(RELAY_2, OUTPUT); digitalWrite(RELAY_2, HIGH);
  pinMode(RELAY_3, OUTPUT); digitalWrite(RELAY_3, HIGH);
  pinMode(RELAY_4, OUTPUT); digitalWrite(RELAY_4, HIGH);

  Serial2.begin(4800, SERIAL_8N1, RS485_RX, RS485_TX);
  tempSensor.begin();

  connectWiFi();
  tbClient.setServer(TB_SERVER, 1883);

  Serial.println("System Booted & Connected.");
  Serial.println("----------------------------------------------");
}

void loop() {
  unsigned long currentMillis = millis();

  if (WiFi.status() != WL_CONNECTED) connectWiFi();
  if (!tbClient.connected()) reconnectThingsBoard();
  tbClient.loop();

  // ---------------------------------------------------------
  // TASK 1: อ่านเซ็นเซอร์ pH และอุณหภูมิ (ทุก 2 วินาที)
  // ---------------------------------------------------------
  if (currentMillis - lastSensorRead >= 2000) {
    lastSensorRead = currentMillis;
    
    // คำนวณ pH เบื้องต้น (สมการนี้ต้องนำไป Calibrate ของจริง)
    int phRaw = analogRead(PH_PIN);
    float phVoltage = (phRaw / 4095.0) * 3.3;
    currentPH = 3.5 * phVoltage; // <--- แก้ไขสมการตรงนี้เมื่อได้ค่า Calibrate

    tempSensor.requestTemperatures(); 
    float tempC = tempSensor.getTempCByIndex(0);
    
    if(tempC != DEVICE_DISCONNECTED_C) {
      currentTemp = tempC;
      tempConnected = true;
    } else {
      tempConnected = false;
    }

    processLogicAndControl();
  }

  // ---------------------------------------------------------
  // TASK 2: ถามค่า O2 (ทุก 3 วินาที)
  // ---------------------------------------------------------
  if (currentMillis - lastRS485Poll >= 3000) {
    lastRS485Poll = currentMillis;
    while (Serial2.available()) Serial2.read();
    Serial2.write(doSensorRequest, sizeof(doSensorRequest));
    Serial2.flush(); 
  }

  // ---------------------------------------------------------
  // TASK 3: รับค่า O2
  // ---------------------------------------------------------
  if (Serial2.available()) {
    delay(40);              
    uint8_t rx[32];
    int len = 0;

    while (Serial2.available() && len < sizeof(rx)) {
        rx[len++] = Serial2.read();
    }

    if (len >= 17) {
      uint16_t crcCalc = CRC16(rx, 15);
      uint16_t crcRecv = ((uint16_t)rx[15] << 8) | rx[16];

      if(crcCalc == crcRecv) {
          currentO2 = bytesToFloat(&rx[7]); // ดึงเฉพาะค่า DO mg/L ไปใช้งาน
          processLogicAndControl();
      }
    }
  }

  // ---------------------------------------------------------
  // TASK 4: ส่งข้อมูลเข้า ThingsBoard (ทุก 5 วินาที)
  // ---------------------------------------------------------
  if (currentMillis - lastTelemetrySend >= 5000) {
    lastTelemetrySend = currentMillis;
    
    String payload = "{";
    payload += "\"pH\":" + String(currentPH, 2) + ",";
    payload += "\"temperature\":" + (tempConnected ? String(currentTemp, 2) : "\"error\"") + ",";
    payload += "\"DO_mgL\":" + String(currentO2, 2);
    payload += "}";

    tbClient.publish("v1/devices/me/telemetry", payload.c_str());
    Serial.println("[ThingsBoard] Published: " + payload);
  }
}

