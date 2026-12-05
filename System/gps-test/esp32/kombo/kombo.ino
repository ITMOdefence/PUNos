#include <Wire.h>
#include <math.h>

#define QMC_ADDR 0x0D

unsigned long lastMag = 0;
bool magReady = false;

char gpsLine[256];
size_t gpsLength = 0;
bool collecting = false;

bool initMagnetometer() {
  Wire.beginTransmission(QMC_ADDR);
  Wire.write(0x0B);
  Wire.write(0x01);

  if (Wire.endTransmission() != 0)
    return false;

  Wire.beginTransmission(QMC_ADDR);
  Wire.write(0x09);
  Wire.write(0x1D);

  return Wire.endTransmission() == 0;
}

void setup() {
  Serial.begin(115200);

  // GPS через UART
  Serial2.begin(115200, SERIAL_8N1, 16, 17);

  // Магнитометр через I2C
  Wire.begin(21, 22);
  Wire.setClock(100000);

  magReady = initMagnetometer();
}

void readGPS() {
  while (Serial2.available()) {
    char c = Serial2.read();

    if (c == '$') {
      gpsLength = 0;
      collecting = true;
    }

    if (!collecting)
      continue;

    if (gpsLength >= sizeof(gpsLine) - 1) {
      collecting = false;
      continue;
    }

    gpsLine[gpsLength++] = c;

    if (c == '\n') {
      Serial.write(
        (const uint8_t*)gpsLine, gpsLength
      );
      collecting = false;
    }
  }
}

void readMagnetometer() {
  if (!magReady) {
    magReady = initMagnetometer();
    return;
  }

  Wire.beginTransmission(QMC_ADDR);
  Wire.write(0x00);

  if (Wire.endTransmission(false) != 0) {
    magReady = false;
    return;
  }

  if (Wire.requestFrom(QMC_ADDR, 6) != 6)
    return;

  uint8_t data[6];

  for (int i = 0; i < 6; i++) {
    data[i] = Wire.read();
  }

  int16_t x = (int16_t)(data[0] | (data[1] << 8));
  int16_t y = (int16_t)(data[2] | (data[3] << 8));
  int16_t z = (int16_t)(data[4] | (data[5] << 8));

  if (x == 0 && y == 0 && z == 0) {
    magReady = false;
    return;
  }

  // Предварительная калибровка
  float correctedX = (x + 43.5f) / 369.5f;
  float correctedY = (y - 168.5f) / 886.5f;

  float heading = atan2(correctedY, correctedX)
                  * 180.0 / PI;

  if (heading < 0)
    heading += 360.0;

  // Формирование сообщения
  char body[100];

  snprintf(body, sizeof(body),
           "PMAG,%d,%d,%d,%.2f",
           x, y, z, heading);

  // Контрольная сумма NMEA
  uint8_t checksum = 0;

  for (size_t i = 0; body[i] != '\0'; i++) {
    checksum ^= body[i];
  }

  Serial.printf("$%s*%02X\r\n", body, checksum);
}

void loop() {
  readGPS();

  if (millis() - lastMag >= 500) {
    lastMag = millis();
    readMagnetometer();
  }
}