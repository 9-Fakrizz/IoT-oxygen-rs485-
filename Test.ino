#include <OneWire.h>
#include <DallasTemperature.h>

// ==========================================
// PIN DEFINITIONS
// ==========================================
#define RELAY_1 19
#define RELAY_2 21
#define RELAY_3 22
#define RELAY_4 23

#define PH_PIN 34 // Analog Pin

#define ONE_WIRE_BUS 32 // Digital Pin for One-Wire

#define RS485_RX 17
#define RS485_TX 16

// ==========================================
// INSTANCES & TIMERS
// ==========================================
OneWire oneWire(ONE_WIRE_BUS);
DallasTemperature tempSensor(&oneWire);

unsigned long lastRelayToggle = 0;
unsigned long lastSensorRead = 0;
unsigned long lastRS485Poll = 0;
int currentRelay = 0;

// ชุดคำสั่งอ่านค่า DO, DO Saturation และอุณหภูมิน้ำ (Modbus RTU)
byte doSensorRequest[] = { 0x01, 0x03, 0x00, 0x00, 0x00, 0x06, 0xC5, 0xC8 };

// =========================================================
// CRC16 (Modbus) - สำหรับตรวจสอบความถูกต้องของข้อมูล
// =========================================================
uint16_t CRC16(uint8_t *buf, int len) {
    uint16_t crc = 0xFFFF;
    for (int pos = 0; pos < len; pos++) {
        crc ^= (uint16_t)buf[pos];
        for (int i = 0; i < 8; i++) {
            if (crc & 0x0001) {
                crc >>= 1;
                crc ^= 0xA001;
            } else {
                crc >>= 1;
            }
        }
    }
    crc = ((crc & 0x00FF) << 8) | ((crc & 0xFF00) >> 8);
    return crc;
}

// =========================================================
// Convert 4 bytes -> float (IEEE 754)
// =========================================================
float bytesToFloat(uint8_t *buf) {
    uint32_t value =
        ((uint32_t)buf[0] << 24) |
        ((uint32_t)buf[1] << 16) |
        ((uint32_t)buf[2] << 8)  |
         (uint32_t)buf[3];

    float f;
    memcpy(&f, &value, sizeof(float));
    return f;
}

void setup() {
  Serial.begin(115200);
  
  // Initialize Relays
  pinMode(RELAY_1, OUTPUT); digitalWrite(RELAY_1, HIGH);
  pinMode(RELAY_2, OUTPUT); digitalWrite(RELAY_2, HIGH);
  pinMode(RELAY_3, OUTPUT); digitalWrite(RELAY_3, HIGH);
  pinMode(RELAY_4, OUTPUT); digitalWrite(RELAY_4, HIGH);

  // Initialize UART2 for RS485 (Baud rate 4800)
  Serial2.begin(4800, SERIAL_8N1, RS485_RX, RS485_TX);

  // Initialize One-Wire Temperature Sensor
  tempSensor.begin();

  Serial.println("========== DS18B20 ==========");
  Serial.print("Devices Found : ");
  Serial.println(tempSensor.getDeviceCount());

  DeviceAddress addr;
  if (tempSensor.getAddress(addr,0)) {
      Serial.print("Address : ");
      for(int i=0; i<8; i++) {
          Serial.printf("%02X ", addr[i]);
      }
      Serial.println();
  } else {
      Serial.println("No sensor detected!");
  }
  Serial.println("=============================");

  Serial.println("System Booted. Digital & 4800 Baud Mode Active.");
  Serial.println("----------------------------------------------");
}

void loop() {
  unsigned long currentMillis = millis();

  // ---------------------------------------------------------
  // TASK 1: วนลูปรีเลย์ (ทุก 2 วินาที)
  // ---------------------------------------------------------
  if (currentMillis - lastRelayToggle >= 2000) {
    lastRelayToggle = currentMillis;
    
    digitalWrite(RELAY_1, HIGH); digitalWrite(RELAY_2, HIGH);
    digitalWrite(RELAY_3, HIGH); digitalWrite(RELAY_4, HIGH);

    if (currentRelay == 0)      { digitalWrite(RELAY_1, LOW); }
    else if (currentRelay == 1) { digitalWrite(RELAY_2, LOW); }
    else if (currentRelay == 2) { digitalWrite(RELAY_3, LOW); }
    else if (currentRelay == 3) { digitalWrite(RELAY_4, LOW); }

    currentRelay++;
    if (currentRelay > 3) currentRelay = 0;
  }

  // ---------------------------------------------------------
  // TASK 2: อ่านค่า pH (Analog) และ Temp (Digital) (ทุก 1 วินาที)
  // ---------------------------------------------------------
  if (currentMillis - lastSensorRead >= 1000) {
    lastSensorRead = currentMillis;
    
    // pH Sensor
    int phRaw = analogRead(PH_PIN);
    float phVoltage = (phRaw / 4095.0) * 3.3;

    // DS18B20 Temperature Sensor
    tempSensor.requestTemperatures(); 
    float tempC = tempSensor.getTempCByIndex(0);

    if(tempC == DEVICE_DISCONNECTED_C) {
        Serial.printf("[SENSORS] pH:%d (%.2fV) | DS18B20 : NOT FOUND\n", phRaw, phVoltage);
    } else {
        Serial.printf("[SENSORS] pH:%d (%.2fV) | DS18B20 : %.2f C\n", phRaw, phVoltage, tempC);
    }
  }

  // ---------------------------------------------------------
  // TASK 3: ส่งคำสั่งถามค่าจาก DO Sensor (ทุก 3 วินาที)
  // ---------------------------------------------------------
  if (currentMillis - lastRS485Poll >= 3000) {
    lastRS485Poll = currentMillis;
    
    // ล้างข้อมูลขยะที่อาจค้างอยู่ใน Buffer ก่อนส่งคำสั่งใหม่
    while (Serial2.available()) {
        Serial2.read();
    }

    Serial.println("[RS485] Poll DO Sensor...");
    Serial2.write(doSensorRequest, sizeof(doSensorRequest));
    Serial2.flush(); 
  }

  // ---------------------------------------------------------
  // TASK 4: รอรับข้อมูลและประมวลผลจาก DO Sensor
  // ---------------------------------------------------------
  if (Serial2.available()) {
    // หน่วงเวลาเล็กน้อยเพื่อให้ข้อมูลความเร็ว 4800 baud เข้ามาครบทั้งแพ็กเกจ (17 bytes)
    delay(40);              

    uint8_t rx[32];
    int len = 0;

    // อ่านข้อมูลทั้งหมดเข้าสู่ Array
    while (Serial2.available() && len < sizeof(rx)) {
        rx[len++] = Serial2.read();
    }

    Serial.print("[RS485] RX : ");
    for (int i = 0; i < len; i++) {
        Serial.printf("%02X ", rx[i]);
    }
    Serial.println();

    // เช็คความยาวแพ็กเกจว่าครบถ้วนหรือไม่
    if (len < 17) {
        Serial.println("[RS485] Packet too short");
        return; // ออกจากการประมวลผล ถ้ายาวไม่พอ
    }

    // คำนวณหาค่า CRC16 จาก 15 ไบต์แรก
    uint16_t crcCalc = CRC16(rx, 15);
    // ดึงค่า CRC16 ไบต์ที่ 16 และ 17 ที่ส่งมาจากเซ็นเซอร์ (สลับตำแหน่งให้อยู่ในฟอร์แมต 16-bit)
    uint16_t crcRecv = ((uint16_t)rx[15] << 8) | rx[16];

    Serial.printf("[RS485] CRC Calc : %04X\n", crcCalc);
    Serial.printf("[RS485] CRC Recv : %04X\n", crcRecv);

    // ตรวจสอบความถูกต้องของข้อมูล
    if(crcCalc != crcRecv) {
        Serial.println("[RS485] CRC ERROR - Data corrupted");
        return;
    }

    // ข้อมูลถูกต้อง ทำการแปลง Byte เป็น Float (ตาม Datasheet เซ็นเซอร์)
    float doSat = bytesToFloat(&rx[3]) * 100.0;
    float doValue = bytesToFloat(&rx[7]);
    float waterTemp = bytesToFloat(&rx[11]);

    Serial.println("==================================");
    Serial.printf("DO Saturation : %.1f %%\n", doSat);
    Serial.printf("DO            : %.2f mg/L\n", doValue);
    Serial.printf("Water Temp    : %.2f C\n", waterTemp);
    Serial.println("==================================");
  }
}
