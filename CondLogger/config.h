// ---------------------------------------------------------------------------
// CondLogger configuration  — edit this file, nothing else should need changes
// ---------------------------------------------------------------------------
#pragma once

// ---- Wi-Fi ---------------------------------------------------------------
// Station mode: join an existing network (gives NTP time + LAN access).
// Leave WIFI_STA_SSID empty ("") to always run as an access point.
// Put real credentials in secrets.h (git-ignored; copy secrets.example.h),
// never in this file — the repository is public.
#if __has_include("secrets.h")
#include "secrets.h"
#endif
#ifndef WIFI_STA_SSID
#define WIFI_STA_SSID     ""
#define WIFI_STA_PASS     ""
#endif
#define WIFI_STA_TIMEOUT_MS 15000

// Fallback / standalone access point (used if STA fails or SSID is empty).
#define WIFI_AP_SSID      "CondLogger"
#ifndef WIFI_AP_PASS
#define WIFI_AP_PASS      "conductivity"   // >= 8 chars; override in secrets.h
#endif
#define MDNS_HOSTNAME     "condlogger"     // -> http://condlogger.local

// NTP (only used in station mode). In AP mode the dashboard pushes the
// browser's clock to the device when you open it.
#define NTP_SERVER        "pool.ntp.org"

// ---- RS-485 / Modbus (EX2000RS factory defaults: RTU, 19200, 8E1, ID 1) ---
#define RS485_TX_PIN      17   // ESP32-S3 -> transceiver DI
#define RS485_RX_PIN      18   // ESP32-S3 <- transceiver RO
#define RS485_DE_PIN      8    // -> transceiver DE and /RE (tied together)
#define MODBUS_BAUD       19200
#define MODBUS_CONFIG     SERIAL_8E1
#define MODBUS_SLAVE_ID   1
#define MODBUS_TIMEOUT_MS 800  // manual: slave may need ~0.5 s to answer

// ---- Logging ---------------------------------------------------------------
#define SAMPLE_PERIOD_MS  1000   // 1 Hz
#define RAM_HISTORY       900    // points kept in RAM for the live chart (15 min @1 Hz)
#define FS_HIGH_WATER_PCT 90     // delete oldest session file above this fill level
#define STATUS_LED_PIN    48     // DevKitC-1 RGB LED (WS2812) – set -1 to disable
