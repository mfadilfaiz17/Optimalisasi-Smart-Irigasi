#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <SPIFFS.h>
#include <WebServer.h>
#include <Wire.h>
#include <Adafruit_INA219.h>
#include <LiquidCrystal_I2C.h>
#include <Preferences.h>
#include <esp_task_wdt.h>
#include <esp_system.h>

#define MATIKAN_BROWNOUT_DETECTOR 0 // 0 = aktif (rekomendasi), 1 = nonaktif (darurat)
#define AKTIFKAN_LOG_NVS          1 // 1 = simpan histori reset & tegangan ke NVS

#if MATIKAN_BROWNOUT_DETECTOR
#include "soc/soc.h"
#include "soc/rtc_cntl_reg.h"
#endif

// --- Konfigurasi ---
const char* WIFI_STA_SSID = "Mimi kos";
const char* WIFI_STA_PASS = "43211234";

const char* FONNTE_TOKEN  = "8SMX9TeCE5Ksuy7tvhCh";
const char* FONNTE_TARGET = "6285225409871";
const char* KONTROL_PIN   = "4444";

const wifi_power_t DAYA_WIFI_TX = WIFI_POWER_8_5dBm;

const int PIN_SOIL  = 34;
const int PIN_FLOAT = 27;
const int PIN_RELAY = 26;
const int PIN_SDA   = 21;
const int PIN_SCL   = 22;

const int ADC_KERING = 3320;
const int ADC_BASAH  = 2500;
const float ARUS_MIN = 0.195f;
const float ARUS_MAX = 0.455f;

const unsigned long JEDA_START_PROTEKSI_MS = 2000UL; // Jeda awal pompa buang gelembung
const int BATAS_HITUNGAN_DRY = 12;
const int BATAS_HITUNGAN_OC  = 3;

// --- Struktur Data ---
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

// --- Variabel Global ---
WebServer server(80);
Adafruit_INA219 ina219(0x40);
LiquidCrystal_I2C* lcd = nullptr;
uint8_t alamatLCD = 0;

QueueHandle_t queueSensor;
QueueHandle_t queueWA;
SemaphoreHandle_t mutexData;
SemaphoreHandle_t mutexI2C;

#if AKTIFKAN_LOG_NVS
SemaphoreHandle_t mutexNVS;
Preferences prefs;
String g_nvsHistori = "";
uint32_t g_nvsBootKe = 0;
uint32_t g_nvsSavedIdleMv = 0;
uint32_t g_nvsSavedMinMv = 0;
uint32_t g_nvsLastFlushMs = 0;
volatile bool g_nvsStopSave = false;
volatile bool g_nvsPerluFlush = false;
char g_nvsLastStage[16] = "BOOT";
char g_nvsPrevStage[16] = "-";
uint32_t g_nvsPrevMinMv = 0;
#endif

DataSistem dataTerkini = {0, false, 0.0f, false, "INIT", 0};
volatile bool resetErrorManual = false;
volatile bool g_pompaSedangAktif = false;
volatile bool g_inaAktif = false;
volatile bool g_lcdPerluResync = false;
volatile uint32_t g_waktuTransisiPompa = 0;
volatile float g_busV = 0.0f;
volatile float g_minBusV = 99.0f;
esp_reset_reason_t g_sebabRestart = ESP_RST_UNKNOWN;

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

// --- Utilitas & Log NVS ---
const char* namaReset(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON:  return "POWERON";
    case ESP_RST_EXT:      return "EXT";
    case ESP_RST_SW:       return "SW";
    case ESP_RST_PANIC:    return "PANIC";
    case ESP_RST_INT_WDT:  return "INT_WDT";
    case ESP_RST_TASK_WDT: return "TASK_WDT";
    case ESP_RST_WDT:      return "WDT";
    case ESP_RST_BROWNOUT: return "BROWNOUT";
    default:               return "LAINNYA";
  }
}

const char* kodeResetPendek(uint8_t r) {
  switch ((esp_reset_reason_t)r) {
    case ESP_RST_POWERON:  return "PWR";
    case ESP_RST_EXT:      return "EXT";
    case ESP_RST_SW:       return "SW";
    case ESP_RST_PANIC:    return "PAN";
    case ESP_RST_INT_WDT:  return "IWDT";
    case ESP_RST_TASK_WDT: return "TWDT";
    case ESP_RST_WDT:      return "WDT";
    case ESP_RST_BROWNOUT: return "BRO";
    default:               return "OTH";
  }
}

void catatSampelBusV(float v) {
  if (isnan(v) || v < 0.5f || v > 26.0f) return;
  g_busV = v;
  if (v < g_minBusV) {
    g_minBusV = v;
#if AKTIFKAN_LOG_NVS
    uint32_t mv = (uint32_t)(v * 1000.0f + 0.5f);
    if (g_nvsSavedMinMv == 0 || (mv < g_nvsSavedMinMv && (g_nvsSavedMinMv - mv) >= 50)) {
      g_nvsPerluFlush = true;
    }
#endif
  }
}

// Catatan: jangan panggil fungsi nvs*() sambil memegang mutexI2C atau mutexData
void nvsInit() {
#if AKTIFKAN_LOG_NVS
  prefs.begin("irigasi_log", false);

  uint32_t prevBoot   = prefs.getUInt("boot", 0);
  uint8_t  prevRst    = prefs.getUChar("rst", 0);
  uint32_t prevRun    = prefs.getUInt("runms", 0);
  String   prevStg    = prefs.isKey("stage") ? prefs.getString("stage", "-") : "-";
  uint32_t prevIdleMv = prefs.getUInt("idlemv", 0);
  uint32_t prevMinMv  = prefs.getUInt("minmv", 0);
  g_nvsHistori        = prefs.isKey("hist") ? prefs.getString("hist", "") : "";

  strncpy(g_nvsPrevStage, prevStg.c_str(), sizeof(g_nvsPrevStage) - 1);
  g_nvsPrevStage[sizeof(g_nvsPrevStage) - 1] = '\0';
  g_nvsPrevMinMv = prevMinMv;

  if (prevBoot > 0) {
    char entry[96];
    snprintf(entry, sizeof(entry), "#%lu:%s/%s/%lus(i%.2f->m%.2fV) ",
             (unsigned long)prevBoot,
             kodeResetPendek(prevRst),
             g_nvsPrevStage,
             (unsigned long)(prevRun / 1000),
             prevIdleMv / 1000.0f,
             prevMinMv / 1000.0f);
    g_nvsHistori += entry;
    if (g_nvsHistori.length() > 300) {
      int cut = g_nvsHistori.indexOf(' ', g_nvsHistori.length() - 300);
      if (cut >= 0 && cut + 1 < (int)g_nvsHistori.length()) {
        g_nvsHistori = g_nvsHistori.substring(cut + 1);
      } else {
        g_nvsHistori = g_nvsHistori.substring(g_nvsHistori.length() - 300);
      }
    }
    prefs.putString("hist", g_nvsHistori);
  }

  g_nvsBootKe = prevBoot + 1;
  g_nvsSavedIdleMv = (g_busV >= 0.5f) ? (uint32_t)(g_busV * 1000.0f + 0.5f) : 0;
  g_nvsSavedMinMv  = (g_minBusV < 90.0f) ? (uint32_t)(g_minBusV * 1000.0f + 0.5f) : 0;
  strncpy(g_nvsLastStage, "BOOT", sizeof(g_nvsLastStage) - 1);
  g_nvsLastStage[sizeof(g_nvsLastStage) - 1] = '\0';

  prefs.putUInt("boot", g_nvsBootKe);
  prefs.putUChar("rst", (uint8_t)g_sebabRestart);
  prefs.putUInt("runms", 0);
  prefs.putString("stage", g_nvsLastStage);
  prefs.putUInt("idlemv", g_nvsSavedIdleMv);
  prefs.putUInt("minmv", g_nvsSavedMinMv);
  g_nvsLastFlushMs = millis();
  g_nvsPerluFlush = false;
#endif
}

void nvsCetakLog() {
#if AKTIFKAN_LOG_NVS
  if (mutexNVS != nullptr && xSemaphoreTake(mutexNVS, pdMS_TO_TICKS(150)) == pdTRUE) {
    Serial.println("\n--- RIWAYAT NVS (irigasi_log) ---");
    Serial.printf("Sesi=#%lu | Reset=%s | Stage=%s | idle=%.2fV | min=%.2fV | Rekam=%s\n",
                  (unsigned long)g_nvsBootKe,
                  kodeResetPendek((uint8_t)g_sebabRestart),
                  g_nvsLastStage,
                  g_nvsSavedIdleMv / 1000.0f,
                  (g_minBusV < 90.0f) ? (float)g_minBusV : 0.0f,
                  g_nvsStopSave ? "JEDA" : "AKTIF");
    Serial.printf("HISTORI: %s\n", g_nvsHistori.length() ? g_nvsHistori.c_str() : "(kosong)");
    Serial.println("Perintah: i=info | l=log NVS | x=hapus log & jeda | r=reset error\n");
    xSemaphoreGive(mutexNVS);
  }
#else
  Serial.println("[NVS] Nonaktif (AKTIFKAN_LOG_NVS = 0).");
#endif
}

void nvsHapusLog() {
#if AKTIFKAN_LOG_NVS
  if (mutexNVS != nullptr && xSemaphoreTake(mutexNVS, pdMS_TO_TICKS(200)) == pdTRUE) {
    prefs.clear();
    g_nvsHistori = "";
    g_nvsBootKe = 0;
    g_nvsSavedIdleMv = 0;
    g_nvsSavedMinMv = 0;
    g_nvsStopSave = true;
    g_nvsPerluFlush = false;
    xSemaphoreGive(mutexNVS);
  }
  Serial.println("[NVS] Log dihapus & rekam dijeda sampai restart berikutnya.");
#else
  Serial.println("[NVS] Nonaktif (AKTIFKAN_LOG_NVS = 0).");
#endif
}

void nvsSimpanStage(const char* stage, bool hanyaJikaBoot = false) {
#if AKTIFKAN_LOG_NVS
  if (g_nvsStopSave || mutexNVS == nullptr) return;
  if (xSemaphoreTake(mutexNVS, pdMS_TO_TICKS(80)) == pdTRUE) {
    if (!g_nvsStopSave &&
        (!hanyaJikaBoot || strcmp(g_nvsLastStage, "BOOT") == 0) &&
        strcmp(g_nvsLastStage, stage) != 0) {
      strncpy(g_nvsLastStage, stage, sizeof(g_nvsLastStage) - 1);
      g_nvsLastStage[sizeof(g_nvsLastStage) - 1] = '\0';
      prefs.putString("stage", g_nvsLastStage);
      prefs.putUInt("runms", millis());
      if (g_minBusV < 90.0f) {
        uint32_t mv = (uint32_t)(g_minBusV * 1000.0f + 0.5f);
        if (g_nvsSavedMinMv == 0 || mv < g_nvsSavedMinMv) {
          g_nvsSavedMinMv = mv;
          prefs.putUInt("minmv", g_nvsSavedMinMv);
        }
      }
      g_nvsLastFlushMs = millis();
      g_nvsPerluFlush = false;
    }
    xSemaphoreGive(mutexNVS);
  }
#else
  (void)stage;
  (void)hanyaJikaBoot;
#endif
}

void nvsFlushBerkala(bool pompaSedangIdle) {
#if AKTIFKAN_LOG_NVS
  if (g_nvsStopSave || mutexNVS == nullptr) return;
  uint32_t kini = millis();
  bool waktunya = (kini - g_nvsLastFlushMs >= 60000UL);
  bool perluDrop = g_nvsPerluFlush && pompaSedangIdle;
  if (!waktunya && !perluDrop) return;

  if (xSemaphoreTake(mutexNVS, pdMS_TO_TICKS(60)) == pdTRUE) {
    if (!g_nvsStopSave) {
      prefs.putUInt("runms", kini);
      if (g_nvsSavedIdleMv == 0 && g_busV >= 0.5f && pompaSedangIdle) {
        g_nvsSavedIdleMv = (uint32_t)(g_busV * 1000.0f + 0.5f);
        prefs.putUInt("idlemv", g_nvsSavedIdleMv);
      }
      if (g_minBusV < 90.0f) {
        uint32_t mv = (uint32_t)(g_minBusV * 1000.0f + 0.5f);
        if (g_nvsSavedMinMv == 0 || mv < g_nvsSavedMinMv) {
          g_nvsSavedMinMv = mv;
          prefs.putUInt("minmv", g_nvsSavedMinMv);
        }
      }
      g_nvsLastFlushMs = kini;
      g_nvsPerluFlush = false;
    }
    xSemaphoreGive(mutexNVS);
  }
#else
  (void)pompaSedangIdle;
#endif
}

void nvsCatatDiag(const char* diag) {
  if (strcmp(diag, "IRIGASI NORMAL") == 0)      nvsSimpanStage("NORMAL");
  else if (strcmp(diag, "TANAH CUKUP") == 0)    nvsSimpanStage("TANAH_OK");
  else if (strcmp(diag, "AIR HABIS") == 0)      nvsSimpanStage("AIR_HBS");
  else if (strcmp(diag, "SOIL ERROR") == 0)     nvsSimpanStage("SOIL_ERR");
  else if (strcmp(diag, "OVERCURRENT") == 0)    nvsSimpanStage("OC_LOCK");
  else if (strcmp(diag, "DRY RUN") == 0)        nvsSimpanStage("DRY_LOCK");
  else if (strcmp(diag, "DRY RUN TUNGGU") == 0) nvsSimpanStage("DRY_WAIT");
}

void antrekanNotifikasiWA(const char* pesan) {
  if (queueWA == nullptr) return;
  PesanWA paket;
  strncpy(paket.isi, pesan, sizeof(paket.isi) - 1);
  paket.isi[sizeof(paket.isi) - 1] = '\0';
  xQueueSend(queueWA, &paket, 0);
}

// --- Perangkat I2C & Pembacaan Sensor ---
void sinkronkan4BitLCD() {
  if (lcd == nullptr) return;
  lcd->command(0x33);
  delay(5);
  lcd->command(0x32);
  delay(1);
  lcd->command(0x28);
  delayMicroseconds(150);
  lcd->command(0x0C);
  delayMicroseconds(150);
}

// Fungsi I2C berikut wajib dipanggil saat mutexI2C dipegang (atau di setup)
bool cobaInitINA219() {
  Wire.beginTransmission(0x40);
  if (Wire.endTransmission() != 0) {
    g_inaAktif = false;
    return false;
  }
  if (!ina219.begin(&Wire)) {
    g_inaAktif = false;
    return false;
  }
  ina219.setCalibration_32V_2A();
  Wire.setClock(50000);
  Wire.setTimeOut(50);
  g_inaAktif = true;

  catatSampelBusV(ina219.getBusVoltage_V());
  return true;
}

bool cobaInitLCD() {
  const uint8_t kandidat[] = {0x27, 0x3F};
  for (int i = 0; i < 2; i++) {
    uint8_t addr = kandidat[i];
    Wire.beginTransmission(addr);
    if (Wire.endTransmission() == 0) {
      if (lcd != nullptr) {
        delete lcd;
        lcd = nullptr;
      }
      alamatLCD = addr;
      lcd = new LiquidCrystal_I2C(alamatLCD, 16, 2);
      lcd->init();
      Wire.setClock(50000);
      Wire.setTimeOut(50);
      lcd->backlight();
      prevBaris0[0] = '\0';
      prevBaris1[0] = '\0';
      return true;
    }
  }
  return false;
}

// Clock recovery 9 pulse SCL jika bus I2C macet akibat noise pompa
void pulihkanBusI2C() {
  Wire.end();
  pinMode(PIN_SDA, INPUT_PULLUP);
  digitalWrite(PIN_SCL, HIGH);
  pinMode(PIN_SCL, OUTPUT);

  for (int i = 0; i < 9; i++) {
    digitalWrite(PIN_SCL, LOW);
    delayMicroseconds(10);
    digitalWrite(PIN_SCL, HIGH);
    delayMicroseconds(10);
  }

  digitalWrite(PIN_SDA, LOW);
  pinMode(PIN_SDA, OUTPUT);
  delayMicroseconds(10);
  digitalWrite(PIN_SCL, HIGH);
  delayMicroseconds(10);
  digitalWrite(PIN_SDA, HIGH);
  delayMicroseconds(10);

  pinMode(PIN_SDA, INPUT);
  pinMode(PIN_SCL, INPUT);

  Wire.begin(PIN_SDA, PIN_SCL);
  Wire.setClock(50000);
  Wire.setTimeOut(50);

  cobaInitINA219();
  g_lcdPerluResync = true;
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

// 32 sampel dalam 1 siklus PLN 50Hz (20 ms), lalu trimmed mean 16 data tengah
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

  uint32_t total = 0;
  for (int i = 8; i < 24; i++) {
    total += sampel[i];
  }
  return constrain((int)(total / 16), 0, 4095);
}

float bacaBusV() {
  if (!g_inaAktif) return -1.0f;
  Wire.beginTransmission(0x40);
  if (Wire.endTransmission() != 0) return -1.0f;
  float v = ina219.getBusVoltage_V();
  if (isnan(v) || v < 0.0f || v > 26.0f) return -1.0f;
  return v;
}

float bacaArusMedian() {
  if (!g_inaAktif) return -1.0f;
  float sampel[3];
  int valid = 0;

  for (int i = 0; i < 3; i++) {
    Wire.beginTransmission(0x40);
    if (Wire.endTransmission() == 0) {
      float baca = ina219.getCurrent_mA() / 1000.0f;
      if (!isnan(baca) && baca >= -0.02f && baca < 3.2f) {
        if (baca < 0.0f) baca = 0.0f;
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

// --- Endpoint Web ---
void handleDataSensor() {
  DataSistem salinan = {0, false, 0.0f, false, "INIT", 0};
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

// --- Core 1: Task Sensor ---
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

    if (adcMentah < 900 || adcMentah > 3950) {
      hitunganSoilError++;
      if (hitunganSoilError >= 50) soilTervalidasi = false;
    } else {
      hitunganSoilError = 0;
      soilTervalidasi = true;
    }

    // Kompensasi pergeseran ADC saat pompa aktif & smoothing EMA
    if (soilTervalidasi && (sekarang - waktuTransisiPompa >= 450)) {
      if (pompaKini && !sudahHitungOffset) {
        sudahHitungOffset = true;
        offsetDinamisPompa = constrain(adcSebelumPompa - (float)adcMentah, -150.0f, 150.0f);
      }

      float adcTerkoreksi = constrain((float)adcMentah + (pompaKini ? offsetDinamisPompa : 0.0f), 0.0f, 4095.0f);
      float alpha = (adcTerkoreksi < adcEMA) ? 0.08f : 0.22f;
      float adcTarget = ((1.0f - alpha) * adcEMA) + (alpha * adcTerkoreksi);
      if (pompaKini) {
        float langkah = constrain(adcTarget - adcEMA, -1.5f, 1.5f);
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

    // Debounce float switch (tunggu lebih lama setelah air pernah kosong)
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
    info = manual ? "Air  kosong, siram dihentikan. Cek / Isi air, lalu tekan Siram lagi di dashboard."
                  : "Air kosong, pompa ditahan mati. Cek / Isi air, pompa lanjut sendiri setelah air terdeteksi 5 detik.";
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

// --- Core 1: Task Proteksi & Kontrol ---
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
  unsigned long waktuBacaBusIdle = 0;
  unsigned long waktuPulihI2C = 0;
  unsigned long waktuLogDrop = 0;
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

  if (g_sebabRestart == ESP_RST_TASK_WDT || g_sebabRestart == ESP_RST_INT_WDT || g_sebabRestart == ESP_RST_WDT ||
      g_sebabRestart == ESP_RST_PANIC || g_sebabRestart == ESP_RST_BROWNOUT) {
    char msgRst[240];
#if AKTIFKAN_LOG_NVS
    snprintf(msgRst, sizeof(msgRst),
             "SMART IRIGASI\nPERINGATAN: Alat restart sendiri (%s)\nSesi lalu: %s | minV=%.2fV\nRelay dimatikan, mode kembali Otomatis.",
             namaReset(g_sebabRestart),
             g_nvsPrevStage[0] ? g_nvsPrevStage : "-",
             g_nvsPrevMinMv / 1000.0f);
#else
    snprintf(msgRst, sizeof(msgRst),
             "SMART IRIGASI\nPERINGATAN: Alat restart sendiri (%s)\nRelay dimatikan, mode kembali Otomatis. Periksa adaptor dan kabel.",
             namaReset(g_sebabRestart));
#endif
    antrekanNotifikasiWA(msgRst);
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
      strncpy(labelDiagnosis, "STANDBY", sizeof(labelDiagnosis) - 1);
      labelDiagnosis[sizeof(labelDiagnosis) - 1] = '\0';
      g_modeManual = false;
      g_siramSampai = 0;
      menungguUlang = false;
      percobaanDry = 0;
      waktuArusNormal = 0;
      nvsSimpanStage("RST_MAN");
      Serial.println("[PROTEKSI] Reset manual aktif.");
    }

    if (lockError) {
      if (!sensor.airTersedia) sempatAirKosongSaatLock = true;
      if (strcmp(labelDiagnosis, "OVERCURRENT") != 0 && !kunciDariManual &&
          (sensor.persenTanah > 60 || (sempatAirKosongSaatLock && sensor.airTersedia))) {
        lockError = false;
        sempatAirKosongSaatLock = false;
        percobaanDry = 0;
        hitunganOvercurrent = 0;
        hitunganDryRun = 0;
        strncpy(labelDiagnosis, "STANDBY", sizeof(labelDiagnosis) - 1);
        labelDiagnosis[sizeof(labelDiagnosis) - 1] = '\0';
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

    // Lapisan 1: Pengaman
    bool airOk = sensor.statusAirValid && sensor.airTersedia;
    bool izin = airOk && sensor.soilValid && !lockError && !menungguUlang;

    // Lapisan 2: Permintaan dari mode (histeresis otomatis 40% - 60%)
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

    bool minta = manual ? siramAktif
                        : (pompaMenyala ? (sensor.persenTanah <= 60) : (sensor.persenTanah < 40));

    // Lapisan 3: Aktuator
    bool nyala = minta && izin;
    bool pompaSebelumnya = pompaMenyala;
    if (nyala != pompaSebelumnya) {
      g_waktuTransisiPompa = sekarang;
      hitunganOvercurrent = 0;
      hitunganDryRun = 0;
      if (nyala) {
        waktuStartPompa = sekarang;
        arusTerakhirValid = 0.0f;
        nvsSimpanStage("POMPA_ON"); // Simpan sebelum relay ON agar bebas gangguan inrush
      }
    }
    pompaMenyala = nyala;

    if (lockError) {
      // Pertahankan label OVERCURRENT / DRY RUN saat terkunci
    } else if (sensor.statusAirValid && !sensor.airTersedia) {
      strncpy(labelDiagnosis, "AIR HABIS", sizeof(labelDiagnosis) - 1);
    } else if (!sensor.soilValid) {
      strncpy(labelDiagnosis, "SOIL ERROR", sizeof(labelDiagnosis) - 1);
    } else if (nyala && !pompaSebelumnya) {
      strncpy(labelDiagnosis, "IRIGASI AKTIF", sizeof(labelDiagnosis) - 1);
    } else if (!nyala) {
      if (pompaSebelumnya && !manual && sensor.persenTanah > 60) {
        strncpy(labelDiagnosis, "TANAH CUKUP", sizeof(labelDiagnosis) - 1);
      } else {
        strncpy(labelDiagnosis, (sensor.persenTanah > 60) ? "TANAH BASAH" : "STANDBY", sizeof(labelDiagnosis) - 1);
      }
    }

    if (menungguUlang) {
      if (sekarang - waktuUlangDry >= 30000UL) {
        menungguUlang = false;
        Serial.println("[PROTEKSI] Jeda 30 detik selesai, pompa boleh mencoba lagi.");
      } else if (airOk) {
        strncpy(labelDiagnosis, "DRY RUN TUNGGU", sizeof(labelDiagnosis) - 1);
      }
    }
    labelDiagnosis[sizeof(labelDiagnosis) - 1] = '\0';

    g_pompaSedangAktif = pompaMenyala;

    float arus_A = pompaMenyala ? arusTerakhirValid : 0.0f;
    bool i2cValid = false;

    if (!pompaMenyala) {
      arusTerakhirValid = 0.0f;
      gagalI2C = 0;
      waktuArusNormal = 0;

      if (sekarang - waktuBacaBusIdle >= 2500) {
        waktuBacaBusIdle = sekarang;
        if (xSemaphoreTake(mutexI2C, pdMS_TO_TICKS(40)) == pdTRUE) {
          if (!g_inaAktif) {
            cobaInitINA219();
          } else {
            float v = bacaBusV();
            if (v >= 0.0f) catatSampelBusV(v);
            else g_inaAktif = false;
          }
          xSemaphoreGive(mutexI2C);
        }
      }
    } else if ((sekarang - waktuStartPompa >= 250) && (sekarang - waktuBacaArus >= 250)) {
      waktuBacaArus = sekarang;
      if (xSemaphoreTake(mutexI2C, pdMS_TO_TICKS(50)) == pdTRUE) {
        if (!g_inaAktif) cobaInitINA219();
        float baca = bacaArusMedian();
        if (baca >= 0.0f) {
          float v = bacaBusV();
          if (v >= 0.0f) catatSampelBusV(v);
          gagalI2C = 0;
          arusTerakhirValid = baca;
          arus_A = baca;
          i2cValid = true;
          if (v >= 0.0f && v < 4.0f && (sekarang - waktuLogDrop >= 2000)) {
            waktuLogDrop = sekarang;
            Serial.printf("[PWR] DROP VIN+=%.2fV saat pompa aktif!\n", v);
          }
        } else {
          gagalI2C++;
          if (gagalI2C >= 2 && (sekarang - waktuPulihI2C >= 1500)) {
            waktuPulihI2C = sekarang;
            pulihkanBusI2C();
          }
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

    // Proteksi arus pompa (Overcurrent & Dry Run)
    if (pompaMenyala && i2cValid && (sekarang - waktuStartPompa > JEDA_START_PROTEKSI_MS)) {
      if (arus_A > ARUS_MAX) {
        hitunganOvercurrent++;
        hitunganDryRun = 0;
        waktuArusNormal = 0;
        if (hitunganOvercurrent >= BATAS_HITUNGAN_OC) {
          pompaMenyala = false;
          g_pompaSedangAktif = false;
          g_waktuTransisiPompa = sekarang;
          lockError = true;
          strncpy(labelDiagnosis, "OVERCURRENT", sizeof(labelDiagnosis) - 1);
          labelDiagnosis[sizeof(labelDiagnosis) - 1] = '\0';
          Serial.printf("[PROTEKSI] OVERCURRENT %.3f A!\n", arus_A);
        }
      } else if (arus_A < ARUS_MIN) {
        hitunganDryRun++;
        hitunganOvercurrent = 0;
        waktuArusNormal = 0;
        if (hitunganDryRun >= BATAS_HITUNGAN_DRY) {
          pompaMenyala = false;
          g_pompaSedangAktif = false;
          g_waktuTransisiPompa = sekarang;
          percobaanDry++;
          if (manual || percobaanDry >= 2) {
            lockError = true;
            kunciDariManual = manual;
            sempatAirKosongSaatLock = false;
            strncpy(labelDiagnosis, "DRY RUN", sizeof(labelDiagnosis) - 1);
            labelDiagnosis[sizeof(labelDiagnosis) - 1] = '\0';
            Serial.printf("[PROTEKSI] DRY-RUN %.3f A! Pompa dikunci, tekan Reset.\n", arus_A);
          } else {
            menungguUlang = true;
            waktuUlangDry = sekarang;
            strncpy(labelDiagnosis, "DRY RUN TUNGGU", sizeof(labelDiagnosis) - 1);
            labelDiagnosis[sizeof(labelDiagnosis) - 1] = '\0';
            Serial.printf("[PROTEKSI] DRY-RUN / TARIK ANGIN %.3f A! Pompa mati, coba lagi 30 detik.\n", arus_A);
          }
        }
      } else {
        hitunganOvercurrent = 0;
        hitunganDryRun = 0;
        strncpy(labelDiagnosis, "IRIGASI NORMAL", sizeof(labelDiagnosis) - 1);
        labelDiagnosis[sizeof(labelDiagnosis) - 1] = '\0';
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

    nvsCatatDiag(labelDiagnosis);
    nvsFlushBerkala(!pompaMenyala);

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
      strncpy(diagnosisTerkirimWA, labelDiagnosis, sizeof(diagnosisTerkirimWA) - 1);
      diagnosisTerkirimWA[sizeof(diagnosisTerkirimWA) - 1] = '\0';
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
      strncpy(dataTerkini.statusDiagnosis, labelDiagnosis, sizeof(dataTerkini.statusDiagnosis) - 1);
      dataTerkini.statusDiagnosis[sizeof(dataTerkini.statusDiagnosis) - 1] = '\0';
      dataTerkini.uptimeMs = sekarang;
      xSemaphoreGive(mutexData);
    }

    vTaskDelayUntil(&xLastWakeTime, xFrequency);
  }
}

// --- Core 1: Task HMI, LCD & WiFi ---
void taskHMI(void* pvParameters) {
  DataSistem salinan = {0, false, 0.0f, false, "INIT", 0};
  uint8_t halamanLCD = 0;
  bool statusPompaSebelumnya = false;
  bool perluSyncSetelahPompaMati = false;
  bool ipSudahDiumumkan = false;
  unsigned long waktuTransisiPompa = 0;
  unsigned long waktuUpdate1000ms = 0;
  unsigned long waktuCekWiFi = 0;
  unsigned long waktuRetryLCD = 0;
  unsigned long waktuPulihLCD = 0;
  uint32_t uptimeTerakhirCetak = 0;

  for (;;) {
    unsigned long sekarang = millis();
    bool wifiOk = (WiFi.status() == WL_CONNECTED);

    if (wifiOk) {
      if (!ipSudahDiumumkan) {
        WiFi.setTxPower(DAYA_WIFI_TX);
        nvsSimpanStage("WIFI_OK", true);
        String ipStr = WiFi.localIP().toString();
        bool sudahTampil = (lcd == nullptr);
        if (lcd != nullptr && xSemaphoreTake(mutexI2C, pdMS_TO_TICKS(80)) == pdTRUE) {
          tulisLCDLive("WiFi TERHUBUNG  ", ipStr.c_str(), true);
          xSemaphoreGive(mutexI2C);
          sudahTampil = true;
        }
        if (sudahTampil) {
          ipSudahDiumumkan = true;
          Serial.println("[WIFI] STA Terhubung: " + ipStr + " (Ketik 'i' info, 'l' log NVS, 'x' hapus log, 'r' reset error)");
          vTaskDelay(pdMS_TO_TICKS(4000));
        }
      }
    } else {
      ipSudahDiumumkan = false;
      bool amanKonekWiFi = (g_waktuTransisiPompa == 0) || ((uint32_t)(sekarang - g_waktuTransisiPompa) >= 4000UL);
      if (amanKonekWiFi && (sekarang - waktuCekWiFi >= 30000)) {
        waktuCekWiFi = sekarang;
        Serial.println("[WIFI] Mencoba ulang koneksi STA...");
        WiFi.disconnect(false);
        vTaskDelay(pdMS_TO_TICKS(50));
        WiFi.begin(WIFI_STA_SSID, WIFI_STA_PASS);
      }
    }

    while (Serial.available() > 0) {
      char cmd = Serial.read();
      if (cmd == 'i' || cmd == 'I') {
        Serial.printf("[INFO] IP=%s (%s) | RSSI=%ddBm | Bus=%.2fV | minV=%.2fV | INA=%s | Reset=%s | Heap=%u\n",
                      WiFi.localIP().toString().c_str(),
                      wifiOk ? "OK" : "OFF",
                      wifiOk ? WiFi.RSSI() : 0,
                      g_busV,
                      (g_minBusV < 90.0f) ? (float)g_minBusV : 0.0f,
                      g_inaAktif ? "OK" : "OFF",
                      namaReset(g_sebabRestart),
                      (unsigned)ESP.getFreeHeap());
      } else if (cmd == 'l' || cmd == 'L') {
        nvsCetakLog();
      } else if (cmd == 'x' || cmd == 'X') {
        nvsHapusLog();
      } else if (cmd == 'r' || cmd == 'R') {
        resetErrorManual = true;
      }
    }

    if (lcd == nullptr && (sekarang - waktuRetryLCD >= 3000)) {
      waktuRetryLCD = sekarang;
      if (xSemaphoreTake(mutexI2C, pdMS_TO_TICKS(50)) == pdTRUE) {
        if (cobaInitLCD()) {
          Serial.printf("[LCD] Terhubung kembali di 0x%02X\n", alamatLCD);
        }
        xSemaphoreGive(mutexI2C);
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
      if (!salinan.pompaAktif) perluSyncSetelahPompaMati = true;
    }

    if (sekarang - waktuUpdate1000ms >= 1000) {
      waktuUpdate1000ms = sekarang;

      if (salinan.uptimeMs != uptimeTerakhirCetak) {
        uptimeTerakhirCetak = salinan.uptimeMs;
        Serial.printf("[%lu ms] Tanah:%3d%% | Air:%-6s | Pompa:%-5s | Bus:%.2fV | Arus:%.3fA | %s\n",
                      (unsigned long)salinan.uptimeMs,
                      salinan.tanah,
                      salinan.airTersedia ? "ADA" : "KOSONG",
                      salinan.pompaAktif ? "AKTIF" : "MATI",
                      g_busV,
                      salinan.arus,
                      salinan.statusDiagnosis);
      }

      if (lcd != nullptr && (sekarang - waktuTransisiPompa >= 300) &&
          xSemaphoreTake(mutexI2C, pdMS_TO_TICKS(80)) == pdTRUE) {
        bool paksaRefresh = false;

        Wire.beginTransmission(alamatLCD);
        if (Wire.endTransmission() != 0) {
          if (sekarang - waktuPulihLCD >= 2000) {
            waktuPulihLCD = sekarang;
            pulihkanBusI2C();
            Wire.beginTransmission(alamatLCD);
            if (Wire.endTransmission() == 0) {
              sinkronkan4BitLCD();
              paksaRefresh = true;
            }
          }
        } else if (g_lcdPerluResync || (!salinan.pompaAktif && perluSyncSetelahPompaMati)) {
          g_lcdPerluResync = false;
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
          snprintf(baris0, sizeof(baris0), "Arus  : %.3f A", salinan.arus);
          char ketBuf[17];
          if (strcmp(salinan.statusDiagnosis, "OVERCURRENT") == 0) {
            snprintf(ketBuf, sizeof(ketBuf), "BAHAYA >%.3fA", ARUS_MAX);
          } else if (strcmp(salinan.statusDiagnosis, "DRY RUN") == 0) {
            snprintf(ketBuf, sizeof(ketBuf), "KERING <%.3fA", ARUS_MIN);
          } else if (strcmp(salinan.statusDiagnosis, "DRY RUN TUNGGU") == 0) {
            snprintf(ketBuf, sizeof(ketBuf), "KERING, TUNGGU");
          } else if (!salinan.pompaAktif) {
            snprintf(ketBuf, sizeof(ketBuf), "Pompa mati");
          } else if (strcmp(salinan.statusDiagnosis, "IRIGASI AKTIF") == 0) {
            snprintf(ketBuf, sizeof(ketBuf), "Membaca arus...");
          } else if (salinan.arus > ARUS_MAX) {
            snprintf(ketBuf, sizeof(ketBuf), "BAHAYA >%.3fA", ARUS_MAX);
          } else if (salinan.arus < ARUS_MIN) {
            snprintf(ketBuf, sizeof(ketBuf), "RENDAH <%.3fA", ARUS_MIN);
          } else {
            snprintf(ketBuf, sizeof(ketBuf), "Arus normal");
          }
          snprintf(baris1, sizeof(baris1), "%-16.16s", ketBuf);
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

// --- Core 0: Web Server & WhatsApp ---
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

void taskWhatsApp(void* pvParameters) {
  PesanWA paket;

  for (;;) {
    if (xQueueReceive(queueWA, &paket, portMAX_DELAY) == pdTRUE) {
      vTaskDelay(pdMS_TO_TICKS(3500));

      uint32_t mulaiTunggu = millis();
      while ((millis() - mulaiTunggu < 10000UL) &&
             ((g_waktuTransisiPompa == 0 && millis() < 6000UL) ||
              (g_waktuTransisiPompa != 0 && (uint32_t)(millis() - g_waktuTransisiPompa) < 4000UL))) {
        vTaskDelay(pdMS_TO_TICKS(500));
      }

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
        if (ESP.getFreeHeap() < 40000) {
          Serial.println("[WA] Heap rendah, lewati sementara agar tidak restart.");
          break;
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

// --- Setup & Loop ---
void setup() {
#if MATIKAN_BROWNOUT_DETECTOR
  WRITE_PERI_REG(RTC_CNTL_BROWN_OUT_REG, 0);
#endif

  // Kunci relay OFF paling awal (active-LOW)
  digitalWrite(PIN_RELAY, HIGH);
  pinMode(PIN_RELAY, OUTPUT);

  setCpuFrequencyMhz(160);
  btStop();

  Serial.begin(115200);
  delay(300);

  g_sebabRestart = esp_reset_reason();
  Serial.printf("\n=== SMART IRIGASI EXPO FINAL | Reset=%s | CPU=%uMHz | BOD=%s | NVS=%s ===\n",
                namaReset(g_sebabRestart),
                (unsigned)getCpuFrequencyMhz(),
                MATIKAN_BROWNOUT_DETECTOR ? "OFF" : "ON",
                AKTIFKAN_LOG_NVS ? "ON" : "OFF");

  pinMode(PIN_FLOAT, INPUT);
  analogReadResolution(12);
  analogSetPinAttenuation(PIN_SOIL, ADC_11db);

  Wire.begin(PIN_SDA, PIN_SCL);
  Wire.setClock(50000);
  Wire.setTimeOut(50);

  if (cobaInitINA219()) {
    Serial.printf("[INA219] OK di 0x40 | Bus=%.2fV\n", g_busV);
  } else {
    Serial.println("[INA219] Belum terdeteksi (auto-retry aktif)");
  }

  mutexData   = xSemaphoreCreateMutex();
  mutexI2C    = xSemaphoreCreateMutex();
#if AKTIFKAN_LOG_NVS
  mutexNVS    = xSemaphoreCreateMutex();
#endif
  queueSensor = xQueueCreate(1, sizeof(DataSensorMentah));
  queueWA     = xQueueCreate(5, sizeof(PesanWA));

  nvsInit();
  nvsCetakLog();

  if (cobaInitLCD()) {
    Serial.printf("[LCD] OK di 0x%02X\n", alamatLCD);
    if (g_sebabRestart == ESP_RST_BROWNOUT) {
      tulisLCDLive("RESTART:BROWNOUT", "Cek adaptor/V5! ", true);
      delay(1500);
    }
    tulisLCDLive("SISTEM IRIGASI  ", "Init daya...    ", true);
  } else {
    Serial.println("[LCD] Belum terdeteksi (auto-retry aktif)");
  }

  delay(1000); // Soft-start sebelum lonjakan arus WiFi

  if (!SPIFFS.begin(false)) {
    Serial.println("[SPIFFS] GAGAL mount (tidak diformat agar file web aman).");
  }

  if (lcd != nullptr) {
    tulisLCDLive("SISTEM IRIGASI  ", "WiFi...         ", true);
  }

  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(true);
  WiFi.setTxPower(DAYA_WIFI_TX);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_STA_SSID, WIFI_STA_PASS);

  unsigned long mulaiKonek = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - mulaiKonek < 3500) {
    delay(250);
  }
  if (WiFi.status() == WL_CONNECTED) {
    WiFi.setTxPower(DAYA_WIFI_TX);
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

  xTaskCreatePinnedToCore(taskProteksiDanKontrol, "TaskProteksi", 4096, NULL, 3, NULL, 1);
  xTaskCreatePinnedToCore(taskSensor,             "TaskSensor",   3072, NULL, 2, NULL, 1);
  xTaskCreatePinnedToCore(taskHMI,                "TaskHMI",      4096, NULL, 1, NULL, 1);
  xTaskCreatePinnedToCore(taskWebServer,          "TaskWeb",      6144, NULL, 2, NULL, 0);
  xTaskCreatePinnedToCore(taskWhatsApp,           "TaskWA",       8192, NULL, 1, NULL, 0);
}

void loop() {
  vTaskDelete(NULL);
}