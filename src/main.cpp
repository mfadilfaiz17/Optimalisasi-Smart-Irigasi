#include <Arduino.h>
#include <WiFi.h>
#include <Wire.h>
#include <SPIFFS.h>
#include "soc/soc.h"
#include "soc/rtc_cntl_reg.h"

#include "config.h"
#include "app_state.h"
#include "nvs_logger.h"
#include "hardware_io.h"
#include "wifi_manager.h"
#include "wa_notifier.h"
#include "web_server.h"
#include "mqtt_manager.h"
#include "tasks.h"

void setup() {
#if MATIKAN_BROWNOUT_DETECTOR
  WRITE_PERI_REG(RTC_CNTL_BROWN_OUT_REG, 0);
#endif

  digitalWrite(PIN_RELAY, HIGH);
  pinMode(PIN_RELAY, OUTPUT);

  setCpuFrequencyMhz(160);
  btStop();

  Serial.begin(115200);
  delay(300);

  g_sebabRestart = esp_reset_reason();
  Serial.printf("\n=== SMART IRIGASI EXPO FINAL (EMA + FUZZY + RTOS DEBUG) | Reset=%s | CPU=%uMHz | BOD=%s | NVS=%s ===\n",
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

  mutexData    = xSemaphoreCreateMutex();
  mutexI2C     = xSemaphoreCreateMutex();
  mutexKontrol = xSemaphoreCreateMutex();
  queueSensor = xQueueCreate(1, sizeof(DataSensorMentah));
  queueWA     = xQueueCreate(5, sizeof(PesanWA));

  nvsInit();
  nvsCetakLog();

  if (cobaInitLCD()) {
    Serial.printf("[LCD] OK di 0x%02X\n", getAlamatLCD());
    if (g_sebabRestart == ESP_RST_BROWNOUT) {
      tulisLCDLive("RESTART:BROWNOUT", "Cek adaptor/V5! ", true);
      delay(1500);
    }
    tulisLCDLive("SISTEM IRIGASI  ", "Init daya...    ", true);
  } else {
    Serial.println("[LCD] Belum terdeteksi (auto-retry aktif)");
  }

  delay(1000);

  if (!SPIFFS.begin(false)) {
    Serial.println("[SPIFFS] GAGAL mount (tidak diformat agar file web aman).");
  }

  if (lcdTersedia()) {
    tulisLCDLive("SISTEM IRIGASI  ", "WiFi...         ", true);
  }

  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(true);
  WiFi.setTxPower(DAYA_WIFI_TX);
  WiFi.setAutoReconnect(true);

  if (pilihDanKonekWiFi()) {
    unsigned long mulaiKonek = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - mulaiKonek < 3500) {
      delay(250);
    }
    if (WiFi.status() == WL_CONNECTED) {
      WiFi.setTxPower(DAYA_WIFI_TX);
    }
  }

  resetBufferLCD();
  initWebServer();

  xTaskCreatePinnedToCore(taskProteksiDanKontrol, "TaskProteksi", 4096,  NULL, 3, &hTaskProteksi, 1);
  xTaskCreatePinnedToCore(taskSensor,             "TaskSensor",   3072,  NULL, 2, &hTaskSensor,   1);
  xTaskCreatePinnedToCore(taskHMI,                "TaskHMI",      4096,  NULL, 1, &hTaskHMI,      1);
  xTaskCreatePinnedToCore(taskWebServer,          "TaskWeb",      6144,  NULL, 2, &hTaskWeb,      0);
  xTaskCreatePinnedToCore(taskWhatsApp,           "TaskWA",       10240, NULL, 1, &hTaskWA,       0);
  xTaskCreatePinnedToCore(taskMqtt,               "TaskMqtt",     10240, NULL, 1, &hTaskMqtt,     0);
}

void loop() {
  vTaskDelete(NULL);
}
