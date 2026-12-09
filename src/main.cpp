#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <SPIFFS.h>
#include <WebServer.h>
#include <Wire.h>
#include <Adafruit_INA219.h>
#include <LiquidCrystal_I2C.h>

const char* WIFI_STA_SSID = "Mimi kos";
const char* WIFI_STA_PASS = "43211234";

const char* FONNTE_TOKEN  = "8SMX9TeCE5Ksuy7tvhCh";
const char* FONNTE_TARGET = "6285225409871";

const int PIN_SOIL  = 34;
const int PIN_FLOAT = 27;
const int PIN_RELAY = 26;
const int PIN_LED   = 2;
const int PIN_SDA   = 21;
const int PIN_SCL   = 22;

const int ADC_KERING            = 3800;
const int ADC_BASAH             = 2500;
const int KOMPENSASI_ADC_POMPA  = 150;
const float ARUS_MIN            = 0.145f;
const float ARUS_MAX            = 0.45f;

struct DataSensorMentah {
  int persenTanah;
  bool airTersedia;
  bool statusAirValid;
  uint32_t timestampMs;
};

struct DataSistem {
  int tanah;
  bool airTersedia;
  float arus;
  bool pompaAktif;
  char statusDiagnosis[20];
  uint32_t uptimeMs;
};

struct PesanWA {
  char isi[240];
};

WebServer server(80);
Adafruit_INA219 ina219;
LiquidCrystal_I2C* lcd = nullptr;
uint8_t alamatLCD = 0;

QueueHandle_t queueSensor;
QueueHandle_t queueWA;
SemaphoreHandle_t mutexData;
SemaphoreHandle_t mutexI2C;

DataSistem dataTerkini = {0, false, 0.0f, false, "INIT", 0};
volatile bool resetErrorManual = false;
volatile bool g_pompaSedangAktif = false;

// TAMBAHAN: kontrol manual dari dashboard (0 = tidak aktif)
const char* KONTROL_PIN = "4444";
volatile uint32_t g_siramSampai = 0;
volatile uint32_t g_jedaSampai = 0;
uint8_t g_pinGagal = 0;          // percobaan PIN salah berturut-turut
uint32_t g_blokirSampai = 0;     // 0 = tidak diblokir

char prevBaris0[17] = "";
char prevBaris1[17] = "";

void antrekanNotifikasiWA(const char* pesan) {
  if (queueWA == nullptr) return;
  PesanWA paket;
  strncpy(paket.isi, pesan, sizeof(paket.isi) - 1);
  paket.isi[sizeof(paket.isi) - 1] = '\0';
  xQueueSend(queueWA, &paket, 0);
}

void sinkronkan4BitLCD() {
  if (lcd == nullptr) return;
  lcd->command(0x33);
  delayMicroseconds(50);
  lcd->command(0x32);
  delayMicroseconds(50);
  lcd->command(0x28);
  delayMicroseconds(50);
  lcd->command(0x0C);
  delayMicroseconds(50);
}

void pulihkanBusI2C() {
  Wire.end();
  pinMode(PIN_SDA, INPUT_PULLUP);
  pinMode(PIN_SCL, OUTPUT);

  for (int i = 0; i < 9; i++) {
    digitalWrite(PIN_SCL, HIGH);
    delayMicroseconds(5);
    digitalWrite(PIN_SCL, LOW);
    delayMicroseconds(5);
  }

  Wire.begin(PIN_SDA, PIN_SCL);
  Wire.setClock(50000);
  Wire.setTimeOut(50);
  ina219.begin();
  Wire.setClock(50000);
}

void tulisLCDLive(const char* baris0, const char* baris1, bool paksaTulis = false) {
  if (lcd == nullptr) return;

  char line0[17], line1[17];
  snprintf(line0, sizeof(line0), "%-16.16s", baris0);
  snprintf(line1, sizeof(line1), "%-16.16s", baris1);

  if (paksaTulis || strcmp(line0, prevBaris0) != 0) {
    lcd->setCursor(0, 0);
    lcd->print(line0);
    strcpy(prevBaris0, line0);
  }

  if (paksaTulis || strcmp(line1, prevBaris1) != 0) {
    lcd->setCursor(0, 1);
    lcd->print(line1);
    strcpy(prevBaris1, line1);
  }
}

// Mengambil 32 sampel lalu mengambil kuartil atas (indeks 16..27) untuk membuang drop spike motor
int bacaADCTahanNoise() {
  int sampel[32];
  for (int i = 0; i < 32; i++) {
    sampel[i] = analogRead(PIN_SOIL);
    delayMicroseconds(450);
  }

  // Insertion sort 32 elemen
  for (int i = 1; i < 32; i++) {
    int key = sampel[i];
    int j = i - 1;
    while (j >= 0 && sampel[j] > key) {
      sampel[j + 1] = sampel[j];
      j--;
    }
    sampel[j + 1] = key;
  }

  // Rata-rata indeks 16 sampai 27 (menolak 50% sampel terbawah yang tercemar ripple negatif)
  uint32_t total = 0;
  for (int i = 16; i < 28; i++) {
    total += sampel[i];
  }
  int nilaiBersih = total / 12;

  if (g_pompaSedangAktif) {
    nilaiBersih += KOMPENSASI_ADC_POMPA;
  }

  return constrain(nilaiBersih, 0, 4095);
}

float bacaArusMedian() {
  float sampel[3];
  int valid = 0;

  for (int i = 0; i < 3; i++) {
    Wire.beginTransmission(0x40);
    if (Wire.endTransmission() == 0) {
      float baca = ina219.getCurrent_mA() / 1000.0f;
      if (!isnan(baca) && baca >= 0.0f && baca < 1.0f) {
        sampel[valid++] = baca;
      }
    }
    delayMicroseconds(300);
  }

  if (valid == 0) return -1.0f;
  if (valid == 1) return (sampel[0] < 0.01f) ? 0.0f : sampel[0];
  if (valid == 2) {
    float rata = (sampel[0] + sampel[1]) * 0.5f;
    return (rata < 0.01f) ? 0.0f : rata;
  }

  if (sampel[0] > sampel[1]) { float t = sampel[0]; sampel[0] = sampel[1]; sampel[1] = t; }
  if (sampel[1] > sampel[2]) { float t = sampel[1]; sampel[1] = sampel[2]; sampel[2] = t; }
  if (sampel[0] > sampel[1]) { float t = sampel[0]; sampel[0] = sampel[1]; sampel[1] = t; }

  return (sampel[1] < 0.01f) ? 0.0f : sampel[1];
}

void handleDataSensor() {
  DataSistem salinan;
  if (xSemaphoreTake(mutexData, pdMS_TO_TICKS(50)) == pdTRUE) {
    salinan = dataTerkini;
    xSemaphoreGive(mutexData);
  }

  String json = "{\"tanah\": " + String(salinan.tanah) +
                ", \"air\": \"" + String(salinan.airTersedia ? "Tersedia" : "Kosong") + "\"" +
                ", \"arus\": " + String(salinan.arus, 3) +
                ", \"pompa\": \"" + String(salinan.pompaAktif ? "AKTIF" : "MATI") + "\"" +
                ", \"diagnosis\": \"" + String(salinan.statusDiagnosis) + "\"" +
                ", \"uptime_ms\": " + String(salinan.uptimeMs) + "}";

  server.sendHeader("Cache-Control", "no-store, no-cache, must-revalidate");
  server.send(200, "application/json", json);
}

// TAMBAHAN: aksi kontrol manual (reset | siram | jeda | batal), wajib PIN
void handleKontrol() {
  server.sendHeader("Cache-Control", "no-store");
  uint32_t kini = millis();
  if (g_blokirSampai != 0 && (int32_t)(g_blokirSampai - kini) > 0) {
    uint32_t sisa = (g_blokirSampai - kini) / 1000 + 1;
    server.send(429, "application/json",
                "{\"ok\":false,\"pesan\":\"Terlalu banyak percobaan. Coba lagi dalam " + String(sisa) + " detik\"}");
    return;
  }
  if (g_blokirSampai != 0) g_blokirSampai = 0;

  if (server.arg("pin") != KONTROL_PIN) {
    g_pinGagal++;
    if (g_pinGagal >= 5) {
      g_pinGagal = 0;
      g_blokirSampai = kini + 60000UL;
      if (g_blokirSampai == 0) g_blokirSampai = 1;
      server.send(429, "application/json", "{\"ok\":false,\"pesan\":\"PIN salah 5 kali. Diblokir 60 detik\"}");
      return;
    }
    server.send(403, "application/json",
                "{\"ok\":false,\"pesan\":\"PIN salah (sisa " + String(5 - g_pinGagal) + " percobaan)\"}");
    return;
  }
  g_pinGagal = 0;

  String aksi = server.arg("aksi");
  int menit = server.arg("menit").toInt();
  uint32_t selesai = millis() + (uint32_t)menit * 60000UL;
  if (selesai == 0) selesai = 1;

  if (aksi == "reset") {
    resetErrorManual = true;
  } else if (aksi == "siram" && menit >= 1 && menit <= 5) {
    g_jedaSampai = 0;
    g_siramSampai = selesai;
  } else if (aksi == "jeda" && (menit == 30 || menit == 60)) {
    g_siramSampai = 0;
    g_jedaSampai = selesai;
  } else if (aksi == "batal") {
    g_siramSampai = 0;
    g_jedaSampai = 0;
  } else {
    server.send(400, "application/json", "{\"ok\":false,\"pesan\":\"Aksi tidak valid\"}");
    return;
  }
  server.send(200, "application/json", "{\"ok\":true}");
}

// TAMBAHAN: sisa waktu siram dan jeda (detik) untuk dashboard
void handleStatusKontrol() {
  uint32_t sekarang = millis();
  int32_t sisaSiram = (g_siramSampai != 0) ? (int32_t)(g_siramSampai - sekarang) : 0;
  int32_t sisaJeda = (g_jedaSampai != 0) ? (int32_t)(g_jedaSampai - sekarang) : 0;
  if (sisaSiram < 0) sisaSiram = 0;
  if (sisaJeda < 0) sisaJeda = 0;

  String json = "{\"siram_detik\": " + String(sisaSiram / 1000) +
                ", \"jeda_detik\": " + String(sisaJeda / 1000) + "}";
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", json);
}

// CORE 1 - TASK SENSOR (Sorted Upper-Quartile + EMA Asimetris + Anti-Backflow Float 5 Detik)
void taskSensor(void* pvParameters) {
  TickType_t xLastWakeTime = xTaskGetTickCount();
  const TickType_t xFrequency = pdMS_TO_TICKS(60);

  float adcEMA = bacaADCTahanNoise();
  int hitunganAirLow = 0;
  int hitunganAirHigh = 0;
  bool airTervalidasi = (digitalRead(PIN_FLOAT) == HIGH);
  bool pernahKosong = !airTervalidasi;

  for (;;) {
    int adcBaru = bacaADCTahanNoise();

    // Filter asimetris: jika ADC turun mendadak (kelembapan naik), ikuti bertahap agar lonjakan sesaat tidak melompat
    float alpha = (adcBaru < adcEMA) ? 0.08f : 0.22f;
    adcEMA = ((1.0f - alpha) * adcEMA) + (alpha * adcBaru);

    int persenTanah = constrain(map((int)adcEMA, ADC_KERING, ADC_BASAH, 0, 100), 0, 100);

    if (digitalRead(PIN_FLOAT) == HIGH) {
      hitunganAirHigh++;
      hitunganAirLow = 0;
      int batasValidHigh = pernahKosong ? 85 : 5; // ~5 detik jika baru diisi ulang
      if (hitunganAirHigh >= batasValidHigh) {
        airTervalidasi = true;
        pernahKosong = false;
      }
    } else {
      hitunganAirLow++;
      hitunganAirHigh = 0;
      if (hitunganAirLow >= 5) { // ~300 ms cepat memutus saat air habis
        airTervalidasi = false;
        pernahKosong = true;
      }
    }

    DataSensorMentah paket = {persenTanah, airTervalidasi, true, millis()};
    xQueueOverwrite(queueSensor, &paket);
    vTaskDelayUntil(&xLastWakeTime, xFrequency);
  }
}

// CORE 1 - TASK PROTEKSI & KONTROL
void taskProteksiDanKontrol(void* pvParameters) {
  vTaskDelay(pdMS_TO_TICKS(5000));

  TickType_t xLastWakeTime = xTaskGetTickCount();
  const TickType_t xFrequency = pdMS_TO_TICKS(100);

  DataSensorMentah sensor = {0, false, false, 0};
  bool pompaMenyala = false;
  bool lockError = false;
  char labelDiagnosis[20] = "STANDBY";
  char diagnosisTerkirimWA[20] = "";

  unsigned long waktuStartPompa = 0;
  unsigned long waktuBacaArus = 0;
  unsigned long waktuTerakhirWA = 0;
  float arusTerakhirValid = 0.0f;
  int hitunganOvercurrent = 0;
  int hitunganDryRun = 0;
  int gagalI2C = 0;
  bool siramSebelumnya = false; // TAMBAHAN: kontrol manual

  for (;;) {
    unsigned long sekarang = millis();
    xQueuePeek(queueSensor, &sensor, 0);

    if (resetErrorManual) {
      resetErrorManual = false;
      lockError = false;
      hitunganOvercurrent = 0;
      hitunganDryRun = 0;
      strncpy(labelDiagnosis, "STANDBY", sizeof(labelDiagnosis));
      Serial.println("[PROTEKSI] Reset manual aktif.");
    }

    if (lockError) {
      pompaMenyala = false;
      digitalWrite(PIN_RELAY, HIGH);
    } else if (sensor.statusAirValid && !sensor.airTersedia) {
      pompaMenyala = false;
      digitalWrite(PIN_RELAY, HIGH);
      hitunganOvercurrent = 0;
      hitunganDryRun = 0;
      strncpy(labelDiagnosis, "RISIKO DRY-RUN", sizeof(labelDiagnosis));
    } else if (sensor.statusAirValid && sensor.airTersedia) {
      if (!pompaMenyala && sensor.persenTanah < 40) {
        pompaMenyala = true;
        digitalWrite(PIN_RELAY, LOW);
        waktuStartPompa = sekarang;
        arusTerakhirValid = 0.0f;
        hitunganOvercurrent = 0;
        hitunganDryRun = 0;
        strncpy(labelDiagnosis, "IRIGASI AKTIF", sizeof(labelDiagnosis));
      } else if (pompaMenyala && sensor.persenTanah > 60) {
        pompaMenyala = false;
        digitalWrite(PIN_RELAY, HIGH);
        hitunganOvercurrent = 0;
        hitunganDryRun = 0;
        strncpy(labelDiagnosis, "TANAH CUKUP", sizeof(labelDiagnosis));
      } else if (!pompaMenyala) {
        strncpy(labelDiagnosis, (sensor.persenTanah > 60) ? "TANAH BASAH" : "STANDBY", sizeof(labelDiagnosis));
      }
    }

    // TAMBAHAN: kontrol manual (Jeda dan Siram). Proteksi arus di bawah tetap berjalan.
    {
      uint32_t nowMs = millis();
      bool jedaAktif = (g_jedaSampai != 0) && ((int32_t)(g_jedaSampai - nowMs) > 0);
      bool siramAktif = (g_siramSampai != 0) && ((int32_t)(g_siramSampai - nowMs) > 0);
      if (g_jedaSampai != 0 && !jedaAktif) g_jedaSampai = 0;
      if (g_siramSampai != 0 && !siramAktif) g_siramSampai = 0;

      // Siram dibatalkan otomatis jika terkunci, air habis, atau tanah > 60%
      if (siramAktif && (lockError || !sensor.statusAirValid || !sensor.airTersedia || sensor.persenTanah > 60)) {
        Serial.printf("[SIRAM] Dibatalkan: kunci=%d air=%d tanah=%d\n", (int)lockError, (int)sensor.airTersedia, (int)sensor.persenTanah);
        g_siramSampai = 0;
        siramAktif = false;
      }

      if (jedaAktif) {
        if (pompaMenyala) {
          pompaMenyala = false;
          digitalWrite(PIN_RELAY, HIGH);
          hitunganOvercurrent = 0;
          hitunganDryRun = 0;
        }
        if (!lockError && sensor.airTersedia) {
          strncpy(labelDiagnosis, "JEDA MANUAL", sizeof(labelDiagnosis));
        }
      } else if (siramAktif && !pompaMenyala) {
        pompaMenyala = true;
        digitalWrite(PIN_RELAY, LOW);
        waktuStartPompa = sekarang;
        arusTerakhirValid = 0.0f;
        hitunganOvercurrent = 0;
        hitunganDryRun = 0;
        strncpy(labelDiagnosis, "IRIGASI AKTIF", sizeof(labelDiagnosis));
      } else if (siramSebelumnya && !siramAktif && pompaMenyala && !lockError && sensor.persenTanah >= 40) {
        // Waktu siram habis: kembali ke aturan otomatis (histeresis 40%)
        pompaMenyala = false;
        digitalWrite(PIN_RELAY, HIGH);
        hitunganOvercurrent = 0;
        hitunganDryRun = 0;
        strncpy(labelDiagnosis, "STANDBY", sizeof(labelDiagnosis));
      }
      siramSebelumnya = siramAktif;
    }

    g_pompaSedangAktif = pompaMenyala;

    float arus_A = pompaMenyala ? arusTerakhirValid : 0.0f;
    bool i2cValid = false;

    if (!pompaMenyala) {
      arusTerakhirValid = 0.0f;
      gagalI2C = 0;
    } else if ((sekarang - waktuStartPompa >= 250) && (sekarang - waktuBacaArus >= 250)) {
      waktuBacaArus = sekarang;
      if (xSemaphoreTake(mutexI2C, pdMS_TO_TICKS(50)) == pdTRUE) {
        float baca = bacaArusMedian();
        if (baca >= 0.0f) {
          gagalI2C = 0;
          arusTerakhirValid = baca;
          arus_A = baca;
          i2cValid = true;
        } else {
          gagalI2C++;
          pulihkanBusI2C();
          if (gagalI2C <= 6) {
            arus_A = arusTerakhirValid;
          } else {
            arus_A = 0.0f;
            i2cValid = true;
          }
        }
        xSemaphoreGive(mutexI2C);
      }
    }

    if (pompaMenyala && i2cValid && (sekarang - waktuStartPompa > 2000)) {
      if (arus_A > ARUS_MAX) {
        hitunganOvercurrent++;
        hitunganDryRun = 0;
        if (hitunganOvercurrent >= 3) {
          pompaMenyala = false;
          g_pompaSedangAktif = false;
          lockError = true;
          digitalWrite(PIN_RELAY, HIGH);
          strncpy(labelDiagnosis, "OVERCURRENT", sizeof(labelDiagnosis));
          Serial.printf("[PROTEKSI] OVERCURRENT %.3f A!\n", arus_A);
        }
      } else if (arus_A < ARUS_MIN) {
        hitunganDryRun++;
        hitunganOvercurrent = 0;
        if (hitunganDryRun >= 10) {
          pompaMenyala = false;
          g_pompaSedangAktif = false;
          lockError = true;
          digitalWrite(PIN_RELAY, HIGH);
          strncpy(labelDiagnosis, "NO-LOAD/DRY", sizeof(labelDiagnosis));
          Serial.printf("[PROTEKSI] DRY-RUN / TARIK ANGIN %.3f A! Pompa dikunci mati.\n", arus_A);
        }
      } else {
        hitunganOvercurrent = 0;
        hitunganDryRun = 0;
        strncpy(labelDiagnosis, "IRIGASI NORMAL", sizeof(labelDiagnosis));
      }
    }

    bool statusPenting = (strcmp(labelDiagnosis, "IRIGASI AKTIF") == 0) ||
                         (strcmp(labelDiagnosis, "TANAH CUKUP") == 0) ||
                         (strcmp(labelDiagnosis, "RISIKO DRY-RUN") == 0) ||
                         (strcmp(labelDiagnosis, "OVERCURRENT") == 0) ||
                         (strcmp(labelDiagnosis, "NO-LOAD/DRY") == 0);

    if (statusPenting &&
        strcmp(labelDiagnosis, diagnosisTerkirimWA) != 0 &&
        (sekarang - waktuTerakhirWA > 15000 || waktuTerakhirWA == 0)) {
      strncpy(diagnosisTerkirimWA, labelDiagnosis, sizeof(diagnosisTerkirimWA));
      waktuTerakhirWA = sekarang;

      char msg[240];
      snprintf(msg, sizeof(msg),
               "[SMART IRIGASI]\nStatus: %s\nKelembapan Tanah: %d%%\nAir Tangki: %s\nPompa: %s (%.3f A)",
               labelDiagnosis,
               sensor.persenTanah,
               sensor.airTersedia ? "Tersedia" : "Kosong",
               pompaMenyala ? "AKTIF" : "MATI",
               arus_A);
      antrekanNotifikasiWA(msg);
    }

    if (xSemaphoreTake(mutexData, pdMS_TO_TICKS(20)) == pdTRUE) {
      dataTerkini.tanah = sensor.persenTanah;
      dataTerkini.airTersedia = sensor.airTersedia;
      dataTerkini.arus = arus_A;
      dataTerkini.pompaAktif = pompaMenyala;
      strncpy(dataTerkini.statusDiagnosis, labelDiagnosis, sizeof(dataTerkini.statusDiagnosis));
      dataTerkini.uptimeMs = sekarang;
      xSemaphoreGive(mutexData);
    }

    vTaskDelayUntil(&xLastWakeTime, xFrequency);
  }
}

// CORE 1 - TASK HMI SERIAL, LCD 16x2 & WIFI WATCHDOG
void taskHMI(void* pvParameters) {
  DataSistem salinan;
  uint8_t halamanLCD = 0;
  bool statusPompaSebelumnya = false;
  bool perluSyncSetelahPompaMati = false;
  bool ipSudahDiumumkan = false;
  unsigned long waktuTransisiPompa = 0;
  unsigned long waktuUpdate1000ms = 0;
  unsigned long waktuCekWiFi = 0;
  uint32_t uptimeTerakhirCetak = 0;

  for (;;) {
    unsigned long sekarang = millis();

    // Watchdog Wi-Fi: jika belum terhubung di adaptor, ulangi handshake setiap 12 detik tanpa memblokir sistem
    if (WiFi.status() == WL_CONNECTED) {
      if (!ipSudahDiumumkan) {
        ipSudahDiumumkan = true;
        String ipStr = WiFi.localIP().toString();
        Serial.println("[WIFI] STA Terhubung: " + ipStr + " (Ketik 'i' untuk cek IP, 'r' untuk reset error)");
        if (lcd != nullptr && xSemaphoreTake(mutexI2C, pdMS_TO_TICKS(80)) == pdTRUE) {
          tulisLCDLive("WiFi Terhubung! ", ipStr.c_str(), true);
          xSemaphoreGive(mutexI2C);
          vTaskDelay(pdMS_TO_TICKS(2000));
        }
      }
    } else {
      ipSudahDiumumkan = false;
      if (sekarang - waktuCekWiFi >= 12000) {
        waktuCekWiFi = sekarang;
        Serial.println("[WIFI] Mencoba ulang koneksi STA ke hotspot...");
        WiFi.disconnect(false);
        WiFi.begin(WIFI_STA_SSID, WIFI_STA_PASS);
      }
    }

    while (Serial.available() > 0) {
      char cmd = Serial.read();
      if (cmd == 'i' || cmd == 'I') {
        Serial.printf("[IP] STA: %s (Status: %s)\n",
                      WiFi.localIP().toString().c_str(),
                      WiFi.status() == WL_CONNECTED ? "TERHUBUNG" : "OFFLINE");
      } else if (cmd == 'r' || cmd == 'R') {
        resetErrorManual = true;
      }
    }

    if (xSemaphoreTake(mutexData, pdMS_TO_TICKS(30)) == pdTRUE) {
      salinan = dataTerkini;
      xSemaphoreGive(mutexData);
    }

    if (strcmp(salinan.statusDiagnosis, "INIT") == 0) {
      vTaskDelay(pdMS_TO_TICKS(200));
      continue;
    }

    if (salinan.pompaAktif != statusPompaSebelumnya) {
      statusPompaSebelumnya = salinan.pompaAktif;
      waktuTransisiPompa = sekarang;
      if (!salinan.pompaAktif) {
        perluSyncSetelahPompaMati = true;
      }
    }

    if (sekarang - waktuUpdate1000ms >= 1000) {
      waktuUpdate1000ms = sekarang;

      if (salinan.uptimeMs != uptimeTerakhirCetak) {
        uptimeTerakhirCetak = salinan.uptimeMs;
        Serial.printf("[%lu ms] Tanah:%3d%% | Air:%-6s | Pompa:%-5s | Arus:%.3fA | %s\n",
                      salinan.uptimeMs,
                      salinan.tanah,
                      salinan.airTersedia ? "ADA" : "KOSONG",
                      salinan.pompaAktif ? "AKTIF" : "MATI",
                      salinan.arus,
                      salinan.statusDiagnosis);
      }

      if (lcd != nullptr && (sekarang - waktuTransisiPompa >= 300) &&
          xSemaphoreTake(mutexI2C, pdMS_TO_TICKS(80)) == pdTRUE) {
        bool paksaRefresh = false;

        Wire.beginTransmission(alamatLCD);
        if (Wire.endTransmission() != 0) {
          pulihkanBusI2C();
          sinkronkan4BitLCD();
          paksaRefresh = true;
        } else if (!salinan.pompaAktif && perluSyncSetelahPompaMati) {
          perluSyncSetelahPompaMati = false;
          sinkronkan4BitLCD();
          paksaRefresh = true;
        }

        char baris0[17], baris1[17];
        if (halamanLCD < 2) {
          snprintf(baris0, sizeof(baris0), "Tanah : %3d%%    ", salinan.tanah);
          snprintf(baris1, sizeof(baris1), "Air   : %-8s", salinan.airTersedia ? "TERSEDIA" : "KOSONG");
        } else {
          const char* diagShort = salinan.statusDiagnosis;
          if (strcmp(diagShort, "TANAH BASAH") == 0) diagShort = "BASAH";
          else if (strcmp(diagShort, "TANAH CUKUP") == 0) diagShort = "CUKUP";
          else if (strcmp(diagShort, "IRIGASI AKTIF") == 0) diagShort = "AKTIF";
          else if (strcmp(diagShort, "IRIGASI NORMAL") == 0) diagShort = "NORMAL";
          else if (strcmp(diagShort, "RISIKO DRY-RUN") == 0) diagShort = "AIR HABIS";
          else if (strcmp(diagShort, "OVERCURRENT") == 0) diagShort = "OVERCURR";
          else if (strcmp(diagShort, "NO-LOAD/DRY") == 0) diagShort = "DRY-RUN";

          snprintf(baris0, sizeof(baris0), "Pompa : %-8s", salinan.pompaAktif ? "AKTIF" : "MATI");
          snprintf(baris1, sizeof(baris1), "%.2fA %-10.10s", salinan.arus, diagShort);
        }

        tulisLCDLive(baris0, baris1, paksaRefresh);
        xSemaphoreGive(mutexI2C);
        halamanLCD = (halamanLCD + 1) % 4;
      }
    }

    vTaskDelay(pdMS_TO_TICKS(100));
  }
}

// CORE 0 - TASK WEB SERVER
void taskWebServer(void* pvParameters) {
  for (;;) {
    server.handleClient();
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

// CORE 0 - TASK WHATSAPP FONNTE
void taskWhatsApp(void* pvParameters) {
  PesanWA paket;

  for (;;) {
    if (xQueueReceive(queueWA, &paket, portMAX_DELAY) == pdTRUE) {
      vTaskDelay(pdMS_TO_TICKS(3000));

      if (strcmp(FONNTE_TOKEN, "ISI_TOKEN_FONNTE") == 0 || strlen(FONNTE_TOKEN) < 8) {
        continue;
      }

      if (WiFi.status() != WL_CONNECTED) {
        Serial.println("[WA] WiFi STA belum terhubung.");
        continue;
      }

      WiFiClientSecure client;
      client.setInsecure();
      HTTPClient http;
      http.setTimeout(6000);

      if (http.begin(client, "https://api.fonnte.com/send")) {
        http.addHeader("Authorization", FONNTE_TOKEN);
        http.addHeader("Content-Type", "application/x-www-form-urlencoded");

        String body = "target=" + String(FONNTE_TARGET) + "&message=" + String(paket.isi);
        int httpCode = http.POST(body);
        Serial.printf("[WA] Terkirim (HTTP %d)\n", httpCode);
        http.end();
      }
    }
  }
}

void setup() {
  Serial.begin(115200);
  delay(200);

  pinMode(PIN_LED, OUTPUT);
  digitalWrite(PIN_LED, LOW);
  pinMode(PIN_RELAY, OUTPUT);
  digitalWrite(PIN_RELAY, HIGH);
  pinMode(PIN_FLOAT, INPUT);

  analogReadResolution(12);
  analogSetPinAttenuation(PIN_SOIL, ADC_11db);

  Wire.begin(PIN_SDA, PIN_SCL);
  Wire.setClock(50000);
  Wire.setTimeOut(50);
  ina219.begin();
  Wire.setClock(50000);

  for (uint8_t addr : {0x27, 0x3F}) {
    Wire.beginTransmission(addr);
    if (Wire.endTransmission() == 0) {
      alamatLCD = addr;
      break;
    }
  }

  if (alamatLCD != 0) {
    lcd = new LiquidCrystal_I2C(alamatLCD, 16, 2);
    lcd->init();
    Wire.setClock(50000);
    lcd->backlight();
    tulisLCDLive("SISTEM IRIGASI  ", "Konek WiFi...   ", true);
  }

  SPIFFS.begin(true);

  // Aktifkan modem penuh saat handshake agar DHCP hotspot tidak macet di adaptor 12V
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setTxPower(WIFI_POWER_11dBm);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_STA_SSID, WIFI_STA_PASS);

  unsigned long mulaiKonek = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - mulaiKonek < 4500) {
    delay(250);
  }

  prevBaris0[0] = '\0';
  prevBaris1[0] = '\0';

  server.on("/", HTTP_GET, []() {
    File file = SPIFFS.open("/index.html", "r");
    if (!file) {
      server.send(404, "text/plain", "index.html tidak ditemukan");
      return;
    }
    server.streamFile(file, "text/html; charset=utf-8");
    file.close();
  });

  server.serveStatic("/index.html", SPIFFS, "/index.html");
  server.serveStatic("/style.css", SPIFFS, "/style.css");
  server.serveStatic("/script.js", SPIFFS, "/script.js");
  server.serveStatic("/alur", SPIFFS, "/alur.html");
  server.serveStatic("/alur.html", SPIFFS, "/alur.html");
  server.serveStatic("/alur.css", SPIFFS, "/alur.css");
  server.serveStatic("/alur.js", SPIFFS, "/alur.js");
  server.on("/data_sensor", HTTP_GET, handleDataSensor);
  server.on("/kontrol", HTTP_POST, handleKontrol);
  server.on("/status_kontrol", HTTP_GET, handleStatusKontrol);
  server.begin();

  mutexData   = xSemaphoreCreateMutex();
  mutexI2C    = xSemaphoreCreateMutex();
  queueSensor = xQueueCreate(1, sizeof(DataSensorMentah));
  queueWA     = xQueueCreate(5, sizeof(PesanWA));

  xTaskCreatePinnedToCore(taskProteksiDanKontrol, "TaskProteksi", 4096, NULL, 3, NULL, 1);
  xTaskCreatePinnedToCore(taskSensor,             "TaskSensor",   3072, NULL, 2, NULL, 1);
  xTaskCreatePinnedToCore(taskHMI,                "TaskHMI",      3072, NULL, 1, NULL, 1);
  xTaskCreatePinnedToCore(taskWebServer,          "TaskWeb",      6144, NULL, 2, NULL, 0);
  xTaskCreatePinnedToCore(taskWhatsApp,           "TaskWA",       8192, NULL, 1, NULL, 0);
}

void loop() {
  vTaskDelete(NULL);
}