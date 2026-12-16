#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <SPIFFS.h>
#include <WebServer.h>
#include <Wire.h>
#include <Adafruit_INA219.h>
#include <LiquidCrystal_I2C.h>
#include <esp_task_wdt.h>
#include <esp_system.h>

const char* WIFI_STA_SSID = "Mimi kos";
const char* WIFI_STA_PASS = "43211234";

const char* FONNTE_TOKEN  = "8SMX9TeCE5Ksuy7tvhCh";
const char* FONNTE_TARGET = "6283866624780";

const int PIN_SOIL  = 34;
const int PIN_FLOAT = 27;
const int PIN_RELAY = 26;
const int PIN_LED   = 2;
const int PIN_SDA   = 21;
const int PIN_SCL   = 22;

const int ADC_KERING  = 3320;
const int ADC_BASAH   = 2500;
const float ARUS_MIN  = 0.145f;
const float ARUS_MAX  = 0.455f;

struct DataSensorMentah {
  int persenTanah;
  bool airTersedia;
  bool statusAirValid;
  bool soilValid;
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

// Kontrol manual dari dashboard (0 = tidak aktif)
const char* KONTROL_PIN = "4444";
volatile uint32_t g_siramSampai = 0;
volatile bool g_modeManual = false;
volatile uint32_t g_aktivitasManualTerakhir = 0;
volatile bool g_terkunci = false;
volatile bool g_kunciDariManual = false;
volatile uint8_t g_percobaanDry = 0;
volatile uint32_t g_tungguDrySampai = 0;
uint8_t g_pinGagal = 0;
uint32_t g_blokirSampai = 0;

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

// 32 sampel dalam 1 siklus PLN 50Hz (32 x 625us = 20ms) + trimmed mean tengah (indeks 8..23)
int bacaADCTahanNoise() {
  int sampel[32];
  for (int i = 0; i < 32; i++) {
    sampel[i] = analogRead(PIN_SOIL);
    delayMicroseconds(625);
  }

  for (int i = 1; i < 32; i++) {
    int key = sampel[i];
    int j = i - 1;
    while (j >= 0 && sampel[j] > key) {
      sampel[j + 1] = sampel[j];
      j--;
    }
    sampel[j + 1] = key;
  }

  // Buang 25% sampel terendah dan 25% tertinggi untuk menolak spike atas maupun bawah
  uint32_t total = 0;
  for (int i = 8; i < 24; i++) {
    total += sampel[i];
  }
  return constrain((int)(total / 16), 0, 4095);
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

void handleKontrol() {
  server.sendHeader("Cache-Control", "no-store");
  uint32_t kini = millis();

  if (server.arg("aksi") == "stop") {
    g_siramSampai = 0;
    g_aktivitasManualTerakhir = kini;
    server.send(200, "application/json", "{\"ok\":true}");
    return;
  }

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

  bool siramBerjalan = (g_siramSampai != 0) && ((int32_t)(g_siramSampai - kini) > 0);
  DataSistem salinanKontrol = {0, false, 0.0f, false, "INIT", 0};
  if (xSemaphoreTake(mutexData, pdMS_TO_TICKS(30)) == pdTRUE) {
    salinanKontrol = dataTerkini;
    xSemaphoreGive(mutexData);
  }

  if (aksi == "reset") {
    if (!g_terkunci) {
      server.send(409, "application/json", "{\"ok\":false,\"pesan\":\"Pompa tidak terkunci\"}");
      return;
    }
    if (!salinanKontrol.airTersedia) {
      server.send(409, "application/json", "{\"ok\":false,\"pesan\":\"Air kosong\"}");
      return;
    }
    resetErrorManual = true;
  } else if (aksi == "mode" && server.arg("nilai") == "manual") {
    g_modeManual = true;
    g_aktivitasManualTerakhir = kini;
  } else if (aksi == "mode" && server.arg("nilai") == "otomatis") {
    if (siramBerjalan) {
      server.send(409, "application/json", "{\"ok\":false,\"pesan\":\"Siram sedang berjalan, tekan Stop dulu\"}");
      return;
    }
    if (g_terkunci && g_kunciDariManual) {
      server.send(409, "application/json", "{\"ok\":false,\"pesan\":\"Terkunci dry-run mode manual, gunakan Reset\"}");
      return;
    }
    g_modeManual = false;
  } else if (aksi == "siram" && menit >= 1 && menit <= 5) {
    if (!g_modeManual) {
      server.send(409, "application/json", "{\"ok\":false,\"pesan\":\"Siram hanya bisa di mode Manual\"}");
      return;
    }
    if (g_terkunci) {
      server.send(409, "application/json", "{\"ok\":false,\"pesan\":\"Pompa terkunci\"}");
      return;
    }
    if (!salinanKontrol.airTersedia) {
      server.send(409, "application/json", "{\"ok\":false,\"pesan\":\"Air kosong\"}");
      return;
    }
    if (salinanKontrol.tanah > 60) {
      server.send(409, "application/json", "{\"ok\":false,\"pesan\":\"Tanah sudah di atas 60%\"}");
      return;
    }
    g_siramSampai = selesai;
    g_aktivitasManualTerakhir = kini;
  } else if (aksi == "stop") {
    g_siramSampai = 0;
    g_aktivitasManualTerakhir = kini;
  } else {
    server.send(400, "application/json", "{\"ok\":false,\"pesan\":\"Aksi tidak valid\"}");
    return;
  }
  server.send(200, "application/json", "{\"ok\":true}");
}

void handleStatusKontrol() {
  uint32_t sekarang = millis();
  int32_t sisaSiram = (g_siramSampai != 0) ? (int32_t)(g_siramSampai - sekarang) : 0;
  int32_t sisaTunggu = (g_tungguDrySampai != 0) ? (int32_t)(g_tungguDrySampai - sekarang) : 0;
  if (sisaSiram < 0) sisaSiram = 0;
  if (sisaTunggu < 0) sisaTunggu = 0;

  String json = "{\"mode\": \"" + String(g_modeManual ? "MANUAL" : "OTOMATIS") + "\"" +
                ", \"siram_detik\": " + String(sisaSiram / 1000) +
                ", \"terkunci\": " + String(g_terkunci ? "true" : "false") +
                ", \"kunci_manual\": " + String(g_kunciDariManual ? "true" : "false") +
                ", \"percobaan_dry\": " + String(g_percobaanDry) +
                ", \"tunggu_detik\": " + String(sisaTunggu / 1000) + "}";
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", json);
}

// CORE 1 - TASK SENSOR (50Hz Trimmed Mean + Blanking Relay + Offset Dinamis + Deteksi Kabel Lepas)
void taskSensor(void* pvParameters) {
  TickType_t xLastWakeTime = xTaskGetTickCount();
  const TickType_t xFrequency = pdMS_TO_TICKS(60);

  float adcEMA = bacaADCTahanNoise();
  int hitunganAirLow = 0;
  int hitunganAirHigh = 0;
  int hitunganSoilError = 0;
  bool airTervalidasi = (digitalRead(PIN_FLOAT) == HIGH);
  bool pernahKosong = !airTervalidasi;
  bool soilTervalidasi = true;

  bool statusPompaPrev = g_pompaSedangAktif;
  uint32_t waktuTransisiPompa = 0;
  float adcSebelumPompa = adcEMA;
  float offsetDinamisPompa = 0.0f;
  bool sudahHitungOffset = false;

  for (;;) {
    uint32_t sekarang = millis();
    bool pompaKini = g_pompaSedangAktif;

    // Simpan baseline bersih sesaat sebelum pompa hidup untuk kompensasi drop otomatis
    if (pompaKini != statusPompaPrev) {
      statusPompaPrev = pompaKini;
      waktuTransisiPompa = sekarang;
      if (pompaKini) {
        adcSebelumPompa = adcEMA;
        sudahHitungOffset = false;
      } else {
        offsetDinamisPompa = 0.0f;
      }
    }

    int adcMentah = bacaADCTahanNoise();

    // Validasi rentang wajar sensor tanah (900..3950) untuk mendeteksi kabel lepas/korslet
    if (adcMentah < 900 || adcMentah > 3950) {
      hitunganSoilError++;
      if (hitunganSoilError >= 50) {
        soilTervalidasi = false;
      }
    } else {
      hitunganSoilError = 0;
      soilTervalidasi = true;
    }

    // Lewati 450ms pertama setelah relay berubah agar transien switching tidak masuk filter
    if (soilTervalidasi && (sekarang - waktuTransisiPompa >= 450)) {
      if (pompaKini && !sudahHitungOffset) {
        sudahHitungOffset = true;
        float selisih = adcSebelumPompa - (float)adcMentah;
        offsetDinamisPompa = constrain(selisih, -150.0f, 150.0f);
      }

      float adcTerkoreksi = constrain((float)adcMentah + (pompaKini ? offsetDinamisPompa : 0.0f), 0.0f, 4095.0f);

      // Filter asimetris + pembatas laju saat pompa hidup
      float alpha = (adcTerkoreksi < adcEMA) ? 0.08f : 0.22f;
      float adcTarget = ((1.0f - alpha) * adcEMA) + (alpha * adcTerkoreksi);
      if (pompaKini) {
        float langkah = adcTarget - adcEMA;
        if (langkah > 1.5f) langkah = 1.5f;
        if (langkah < -1.5f) langkah = -1.5f;
        adcEMA += langkah;
      } else {
        adcEMA = adcTarget;
      }
    }

    int persenTanah = constrain(map((int)adcEMA, ADC_KERING, ADC_BASAH, 0, 100), 0, 100);

    static uint32_t logSoilTerakhir = 0;
    if (millis() - logSoilTerakhir >= 1000) {
      logSoilTerakhir = millis();
      Serial.printf("[SOIL] adc=%d ema=%d persen=%d valid=%d pompa=%d\n",
                    adcMentah, (int)adcEMA, persenTanah, (int)soilTervalidasi, (int)pompaKini);
    }

    if (digitalRead(PIN_FLOAT) == HIGH) {
      hitunganAirHigh++;
      hitunganAirLow = 0;
      int batasValidHigh = pernahKosong ? 85 : 5;
      if (hitunganAirHigh >= batasValidHigh) {
        airTervalidasi = true;
        pernahKosong = false;
      }
    } else {
      hitunganAirLow++;
      hitunganAirHigh = 0;
      if (hitunganAirLow >= 5) {
        airTervalidasi = false;
        pernahKosong = true;
      }
    }

    DataSensorMentah paket = {persenTanah, airTervalidasi, true, soilTervalidasi, sekarang};
    xQueueOverwrite(queueSensor, &paket);
    vTaskDelayUntil(&xLastWakeTime, xFrequency);
  }
}

void buatPesanWA(const char* label, int tanah, bool air, bool pompa, float arus, bool manual, char* out, size_t n) {
  const char* judul = "Status berubah";
  const char* info = "Periksa dashboard.";

  if (strcmp(label, "IRIGASI NORMAL") == 0) {
    judul = manual ? "Siram manual berjalan" : "Irigasi berjalan normal";
    info = manual ? "Pompa menyala sesuai timer, arus normal." : "Tanah kering, pompa menyala, arus normal.";
  } else if (strcmp(label, "TANAH CUKUP") == 0) {
    judul = "Irigasi selesai";
    info = "Tanah sudah cukup basah, pompa dimatikan.";
  } else if (strcmp(label, "AIR HABIS") == 0) {
    judul = "PERINGATAN: Air habis";
    info = manual ? "Air tandon kosong, siram dihentikan. Isi tandon, lalu tekan Siram lagi di dashboard."
                  : "Air tandon kosong, pompa ditahan mati. Isi tandon, pompa lanjut sendiri setelah air terdeteksi 5 detik.";
  } else if (strcmp(label, "SOIL ERROR") == 0) {
    judul = "PERINGATAN: Sensor tanah error";
    info = "Pembacaan sensor tanah di luar batas wajar. Periksa kabel konektor sensor tanah.";
  } else if (strcmp(label, "OVERCURRENT") == 0) {
    judul = "PERINGATAN: Arus berlebih";
    info = "Pompa dikunci. Periksa pompa macet atau pipa tersumbat, lalu tekan Reset di dashboard.";
  } else if (strcmp(label, "DRY RUN") == 0) {
    judul = "PERINGATAN: Pompa kering";
    info = "Arus terlalu kecil, pompa dikunci. Periksa pipa isap dan air, lalu tekan Reset di dashboard.";
  } else if (strcmp(label, "DRY RUN TUNGGU") == 0) {
    judul = "Pompa kering, menunggu";
    info = "Pompa dimatikan 30 detik, lalu dicoba sekali lagi.";
  } else if (strcmp(label, "PULIH") == 0) {
    judul = "Sistem kembali normal";
    info = "Peringatan sebelumnya sudah pulih. Pompa mengikuti aturan tanah 40% - 60%.";
  }

  snprintf(out, n, "SMART IRIGASI\n%s\n%s\n\nTanah %d%% | Air %s\nPompa %s %.2f A | Mode %s",
           judul, info, tanah, air ? "ada" : "kosong",
           pompa ? "AKTIF" : "MATI", arus, manual ? "Manual" : "Otomatis");
}

// CORE 1 - TASK PROTEKSI & KONTROL
void taskProteksiDanKontrol(void* pvParameters) {
  vTaskDelay(pdMS_TO_TICKS(5000));

  TickType_t xLastWakeTime = xTaskGetTickCount();
  const TickType_t xFrequency = pdMS_TO_TICKS(100);

  DataSensorMentah sensor = {0, false, false, true, 0};
  bool pompaMenyala = false;
  bool lockError = false;
  bool sempatAirKosongSaatLock = false;
  bool kunciDariManual = false;
  char labelDiagnosis[20] = "STANDBY";
  char diagnosisTerkirimWA[20] = "";
  bool adaPeringatanWA = false;

  unsigned long waktuStartPompa = 0;
  unsigned long waktuBacaArus = 0;
  unsigned long waktuTerakhirWA = 0;
  float arusTerakhirValid = 0.0f;
  int hitunganOvercurrent = 0;
  int hitunganDryRun = 0;
  int gagalI2C = 0;
  bool modeManualSebelumnya = false;

  int percobaanDry = 0;
  bool menungguUlang = false;
  unsigned long waktuUlangDry = 0;
  unsigned long waktuArusNormal = 0;

  esp_task_wdt_init(10, true);
  esp_task_wdt_add(NULL);

  esp_reset_reason_t sebabRestart = esp_reset_reason();
  if (sebabRestart == ESP_RST_TASK_WDT || sebabRestart == ESP_RST_INT_WDT || sebabRestart == ESP_RST_WDT ||
      sebabRestart == ESP_RST_PANIC || sebabRestart == ESP_RST_BROWNOUT) {
    antrekanNotifikasiWA("SMART IRIGASI\nPERINGATAN: Alat restart sendiri\nPenyebab: watchdog, crash, atau listrik drop.\nRelay dimatikan, mode kembali Otomatis. Periksa adaptor dan kabel.");
  }

  for (;;) {
    esp_task_wdt_reset();
    unsigned long sekarang = millis();
    xQueuePeek(queueSensor, &sensor, 0);

    if (resetErrorManual) {
      resetErrorManual = false;
      lockError = false;
      sempatAirKosongSaatLock = false;
      kunciDariManual = false;
      hitunganOvercurrent = 0;
      hitunganDryRun = 0;
      strncpy(labelDiagnosis, "STANDBY", sizeof(labelDiagnosis));
      g_modeManual = false;
      g_siramSampai = 0;
      menungguUlang = false;
      percobaanDry = 0;
      waktuArusNormal = 0;
      Serial.println("[PROTEKSI] Reset manual aktif.");
    }

    if (lockError) {
      if (!sensor.airTersedia) {
        sempatAirKosongSaatLock = true;
      }
      if (strcmp(labelDiagnosis, "OVERCURRENT") != 0 && !kunciDariManual &&
          (sensor.persenTanah > 60 || (sempatAirKosongSaatLock && sensor.airTersedia))) {
        lockError = false;
        sempatAirKosongSaatLock = false;
        percobaanDry = 0;
        hitunganOvercurrent = 0;
        hitunganDryRun = 0;
        strncpy(labelDiagnosis, "STANDBY", sizeof(labelDiagnosis));
        Serial.println("[PROTEKSI] Kunci error dilepas otomatis.");
      }
    } else {
      sempatAirKosongSaatLock = false;
      kunciDariManual = false;
    }

    bool manual = g_modeManual;
    if (manual != modeManualSebelumnya) {
      modeManualSebelumnya = manual;
      if (manual) g_aktivitasManualTerakhir = sekarang;
    }
    if (!manual) g_siramSampai = 0;

    if (menungguUlang && sensor.persenTanah > 60) {
      menungguUlang = false;
      percobaanDry = 0;
    }

    // Lapisan 1 - Pengaman
    bool airOk = sensor.statusAirValid && sensor.airTersedia;
    bool izin = airOk && sensor.soilValid && !lockError && !menungguUlang;

    // Lapisan 2 - Permintaan dari mode
    uint32_t nowMs = millis();
    bool siramAktif = manual && (g_siramSampai != 0) && ((int32_t)(g_siramSampai - nowMs) > 0);
    if (!siramAktif) g_siramSampai = 0;
    if (siramAktif && (!izin || sensor.persenTanah > 60)) {
      Serial.printf("[SIRAM] Dihentikan: kunci=%d air=%d soil=%d tanah=%d\n",
                    (int)lockError, (int)airOk, (int)sensor.soilValid, (int)sensor.persenTanah);
      g_siramSampai = 0;
      siramAktif = false;
    }

    if (manual) {
      if (siramAktif) {
        g_aktivitasManualTerakhir = sekarang;
      } else if (!lockError && g_aktivitasManualTerakhir != 0 && (sekarang - g_aktivitasManualTerakhir >= 1800000UL)) {
        g_modeManual = false;
        manual = false;
        modeManualSebelumnya = false;
        Serial.println("[MODE] Manual 30 menit tanpa aksi, kembali ke Otomatis.");
      }
    }

    bool minta;
    if (manual) {
      minta = siramAktif;
    } else {
      minta = pompaMenyala ? (sensor.persenTanah <= 60) : (sensor.persenTanah < 40);
    }

    // Lapisan 3 - Aktuator
    bool nyala = minta && izin;
    bool pompaSebelumnya = pompaMenyala;
    if (nyala != pompaSebelumnya) {
      hitunganOvercurrent = 0;
      hitunganDryRun = 0;
      if (nyala) {
        waktuStartPompa = sekarang;
        arusTerakhirValid = 0.0f;
      }
    }
    pompaMenyala = nyala;

    if (lockError) {
      // label OVERCURRENT / DRY RUN sudah diset saat pompa dikunci
    } else if (sensor.statusAirValid && !sensor.airTersedia) {
      strncpy(labelDiagnosis, "AIR HABIS", sizeof(labelDiagnosis));
    } else if (!sensor.soilValid) {
      strncpy(labelDiagnosis, "SOIL ERROR", sizeof(labelDiagnosis));
    } else if (nyala && !pompaSebelumnya) {
      strncpy(labelDiagnosis, "IRIGASI AKTIF", sizeof(labelDiagnosis));
    } else if (!nyala) {
      if (pompaSebelumnya && !manual && sensor.persenTanah > 60) {
        strncpy(labelDiagnosis, "TANAH CUKUP", sizeof(labelDiagnosis));
      } else {
        strncpy(labelDiagnosis, (sensor.persenTanah > 60) ? "TANAH BASAH" : "STANDBY", sizeof(labelDiagnosis));
      }
    }

    if (menungguUlang) {
      if (sekarang - waktuUlangDry >= 30000UL) {
        menungguUlang = false;
        Serial.println("[PROTEKSI] Jeda 30 detik selesai, pompa boleh mencoba lagi.");
      } else if (airOk) {
        strncpy(labelDiagnosis, "DRY RUN TUNGGU", sizeof(labelDiagnosis));
      }
    }

    g_pompaSedangAktif = pompaMenyala;

    float arus_A = pompaMenyala ? arusTerakhirValid : 0.0f;
    bool i2cValid = false;

    if (!pompaMenyala) {
      arusTerakhirValid = 0.0f;
      gagalI2C = 0;
      waktuArusNormal = 0;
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
        waktuArusNormal = 0;
        if (hitunganOvercurrent >= 3) {
          pompaMenyala = false;
          g_pompaSedangAktif = false;
          lockError = true;
          strncpy(labelDiagnosis, "OVERCURRENT", sizeof(labelDiagnosis));
          Serial.printf("[PROTEKSI] OVERCURRENT %.3f A!\n", arus_A);
        }
      } else if (arus_A < ARUS_MIN) {
        hitunganDryRun++;
        hitunganOvercurrent = 0;
        waktuArusNormal = 0;
        if (hitunganDryRun >= 10) {
          pompaMenyala = false;
          g_pompaSedangAktif = false;
          percobaanDry++;
          if (manual || percobaanDry >= 2) {
            lockError = true;
            kunciDariManual = manual;
            sempatAirKosongSaatLock = false;
            strncpy(labelDiagnosis, "DRY RUN", sizeof(labelDiagnosis));
            Serial.printf("[PROTEKSI] DRY-RUN %.3f A! Pompa dikunci, tekan Reset.\n", arus_A);
          } else {
            menungguUlang = true;
            waktuUlangDry = sekarang;
            strncpy(labelDiagnosis, "DRY RUN TUNGGU", sizeof(labelDiagnosis));
            Serial.printf("[PROTEKSI] DRY-RUN / TARIK ANGIN %.3f A! Pompa mati, coba lagi 30 detik.\n", arus_A);
          }
        }
      } else {
        hitunganOvercurrent = 0;
        hitunganDryRun = 0;
        strncpy(labelDiagnosis, "IRIGASI NORMAL", sizeof(labelDiagnosis));
        if (waktuArusNormal == 0) waktuArusNormal = sekarang;
        else if (sekarang - waktuArusNormal >= 10000UL) percobaanDry = 0;
      }
    }

    // Satu-satunya titik penulisan relay (active-LOW)
    digitalWrite(PIN_RELAY, pompaMenyala ? LOW : HIGH);
    g_terkunci = lockError;
    g_kunciDariManual = lockError && kunciDariManual;
    g_percobaanDry = (uint8_t)percobaanDry;
    g_tungguDrySampai = menungguUlang ? (waktuUlangDry + 30000UL) : 0;

    bool statusPenting = (strcmp(labelDiagnosis, "IRIGASI NORMAL") == 0) ||
                         (strcmp(labelDiagnosis, "TANAH CUKUP") == 0) ||
                         (strcmp(labelDiagnosis, "AIR HABIS") == 0) ||
                         (strcmp(labelDiagnosis, "SOIL ERROR") == 0) ||
                         (strcmp(labelDiagnosis, "OVERCURRENT") == 0) ||
                         (strcmp(labelDiagnosis, "DRY RUN") == 0) ||
                         (strcmp(labelDiagnosis, "DRY RUN TUNGGU") == 0);

    if (statusPenting &&
        strcmp(labelDiagnosis, diagnosisTerkirimWA) != 0 &&
        (sekarang - waktuTerakhirWA > 15000 || waktuTerakhirWA == 0)) {
      strncpy(diagnosisTerkirimWA, labelDiagnosis, sizeof(diagnosisTerkirimWA));
      waktuTerakhirWA = sekarang;

      char msg[240];
      buatPesanWA(labelDiagnosis, sensor.persenTanah, sensor.airTersedia, pompaMenyala, arus_A, manual, msg, sizeof(msg));
      antrekanNotifikasiWA(msg);
    } else if (!statusPenting) {
      diagnosisTerkirimWA[0] = '\0';
    }

    bool peringatanWA = (strcmp(labelDiagnosis, "AIR HABIS") == 0) ||
                        (strcmp(labelDiagnosis, "SOIL ERROR") == 0) ||
                        (strcmp(labelDiagnosis, "OVERCURRENT") == 0) ||
                        (strcmp(labelDiagnosis, "DRY RUN") == 0) ||
                        (strcmp(labelDiagnosis, "DRY RUN TUNGGU") == 0);
    if (peringatanWA) {
      adaPeringatanWA = true;
    } else if (adaPeringatanWA && (sekarang - waktuTerakhirWA > 15000)) {
      adaPeringatanWA = false;
      waktuTerakhirWA = sekarang;
      char msgPulih[240];
      buatPesanWA("PULIH", sensor.persenTanah, sensor.airTersedia, pompaMenyala, arus_A, manual, msgPulih, sizeof(msgPulih));
      antrekanNotifikasiWA(msgPulih);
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

    if (WiFi.status() == WL_CONNECTED) {
      if (!ipSudahDiumumkan) {
        String ipStr = WiFi.localIP().toString();
        bool sudahTampil = (lcd == nullptr);
        if (lcd != nullptr && xSemaphoreTake(mutexI2C, pdMS_TO_TICKS(80)) == pdTRUE) {
          tulisLCDLive("WiFi TERHUBUNG  ", ipStr.c_str(), true);
          xSemaphoreGive(mutexI2C);
          sudahTampil = true;
        }
        if (sudahTampil) {
          ipSudahDiumumkan = true;
          Serial.println("[WIFI] STA Terhubung: " + ipStr + " (Ketik 'i' untuk cek IP, 'r' untuk reset error)");
          vTaskDelay(pdMS_TO_TICKS(4000)); // IP tampil 4 detik sebelum halaman sensor
        }
      }
    } else {
      ipSudahDiumumkan = false;
      if (sekarang - waktuCekWiFi >= 30000) {
        waktuCekWiFi = sekarang;
        Serial.println("[WIFI] Mencoba ulang koneksi STA ke hotspot...");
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
        } else if (halamanLCD < 4) {
          const char* diagShort = salinan.statusDiagnosis;
          if (strcmp(diagShort, "TANAH BASAH") == 0) diagShort = "BASAH";
          else if (strcmp(diagShort, "TANAH CUKUP") == 0) diagShort = "CUKUP";
          else if (strcmp(diagShort, "IRIGASI AKTIF") == 0) diagShort = "AKTIF";
          else if (strcmp(diagShort, "IRIGASI NORMAL") == 0) diagShort = "NORMAL";
          else if (strcmp(diagShort, "AIR HABIS") == 0) diagShort = "AIR HABIS";
          else if (strcmp(diagShort, "SOIL ERROR") == 0) diagShort = "SOIL ERROR";
          else if (strcmp(diagShort, "OVERCURRENT") == 0) diagShort = "OVERCURR";
          else if (strcmp(diagShort, "DRY RUN") == 0) diagShort = "DRY-RUN";
          else if (strcmp(diagShort, "DRY RUN TUNGGU") == 0) diagShort = "DRY TUNGGU";

          snprintf(baris0, sizeof(baris0), "Pompa : %-8s", salinan.pompaAktif ? "AKTIF" : "MATI");
          snprintf(baris1, sizeof(baris1), "Stat: %-10.10s", diagShort);
        } else if (halamanLCD < 6) {
          // Halaman Arus sendiri (16 karakter per baris)
          snprintf(baris0, sizeof(baris0), "Arus  : %.3f A", salinan.arus);
          // Status arus realtime (maksimal 16 karakter)
          const char* ketArus;
          if (strcmp(salinan.statusDiagnosis, "OVERCURRENT") == 0) ketArus = "BAHAYA >0.45 A";
          else if (strcmp(salinan.statusDiagnosis, "DRY RUN") == 0) ketArus = "KERING <0.145 A";
          else if (strcmp(salinan.statusDiagnosis, "DRY RUN TUNGGU") == 0) ketArus = "KERING, TUNGGU";
          else if (!salinan.pompaAktif) ketArus = "Pompa mati";
          else if (strcmp(salinan.statusDiagnosis, "IRIGASI AKTIF") == 0) ketArus = "Membaca arus...";
          else if (salinan.arus > ARUS_MAX) ketArus = "BAHAYA >0.45 A";
          else if (salinan.arus < ARUS_MIN) ketArus = "RENDAH <0.145 A";
          else ketArus = "Arus normal";
          snprintf(baris1, sizeof(baris1), "%-16.16s", ketArus);
        } else {
          if (WiFi.status() == WL_CONNECTED) {
            String ipLcd = WiFi.localIP().toString();
            snprintf(baris0, sizeof(baris0), "%s", "WiFi : TERHUBUNG");
            snprintf(baris1, sizeof(baris1), "%-16.16s", ipLcd.c_str());
          } else {
            snprintf(baris0, sizeof(baris0), "%s", "WiFi : MENCARI");
            snprintf(baris1, sizeof(baris1), "%s", "Cek hotspot HP");
          }
        }

        tulisLCDLive(baris0, baris1, paksaRefresh);
        xSemaphoreGive(mutexI2C);
        halamanLCD = (halamanLCD + 1) % 8;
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

String urlEncodeWA(const char* s) {
  String out;
  out.reserve(strlen(s) * 2);
  const char* hex = "0123456789ABCDEF";
  for (; *s; s++) {
    unsigned char c = (unsigned char)*s;
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out += (char)c;
    } else {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 15];
    }
  }
  return out;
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

      String body = "target=" + String(FONNTE_TARGET) + "&message=" + urlEncodeWA(paket.isi);

      for (int coba = 1; coba <= 3; coba++) {
        if (WiFi.status() != WL_CONNECTED) {
          Serial.printf("[WA] WiFi belum terhubung (percobaan %d/3).\n", coba);
          vTaskDelay(pdMS_TO_TICKS(10000));
          continue;
        }

        WiFiClientSecure client;
        client.setInsecure();
        HTTPClient http;
        http.setTimeout(6000);

        int httpCode = -1;
        if (http.begin(client, "https://api.fonnte.com/send")) {
          http.addHeader("Authorization", FONNTE_TOKEN);
          http.addHeader("Content-Type", "application/x-www-form-urlencoded");
          httpCode = http.POST(body);
          http.end();
        }
        Serial.printf("[WA] Kirim percobaan %d/3 (HTTP %d)\n", coba, httpCode);
        if (httpCode == 200) break;
        vTaskDelay(pdMS_TO_TICKS(5000));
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
    tulisLCDLive("SISTEM IRIGASI  ", "WiFi...   ", true);
  }

  SPIFFS.begin(true);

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