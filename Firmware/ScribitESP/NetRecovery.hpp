#pragma once

#include <Arduino.h>
#include <stdint.h>
#include "RGBLEDs.hpp"

// Defined in cores/esp32/main.cpp (ExtraFile/main.cpp)
extern volatile bool g_otaAllowed;

enum NetMode : uint8_t
{
    NET_AP = 0,
    NET_STA = 1
};

class NetRecovery
{
public:
    static const uint32_t STA_BOOT_TIMEOUT_MS = 20000;     // Layer 1: boot-time STA -> AP fallback
    static const uint32_t STA_IDLE_LOST_MS = 75000;        // Layer 2: idle STA disconnect -> AP fallback
    static const uint32_t POWER_CYCLE_CLEAR_MS = 15000;    // Layer 4: clear rapid-power-cycle counter after 15s uptime
    static const uint8_t POWER_CYCLE_AP_COUNT = 3;         // Layer 4a: 3 quick power cycles -> Recovery AP + OTA
    static const uint8_t POWER_CYCLE_ROLLBACK_COUNT = 5;   // Layer 4b: 5 quick power cycles -> OTA slot rollback
    static const uint32_t OTA_WINDOW_DEFAULT_MS = 300000;  // 5-minute authenticated STA OTA window

    NetRecovery();

    // Initializes NVS config, handles rapid power-cycle rescue, connects STA or falls back to AP.
    // pollButtonCb (optional) is invoked during STA wait so holding the reset button works even during boot.
    void begin(const uint8_t mac[6], RGBLEDs &leds, void (*pollButtonCb)() = nullptr);

    // Periodic maintenance: clears pcyc after 15s, expires timed OTA window, runs idle STA disconnect fallback.
    void loop(bool isIdle, RGBLEDs &leds);

    // Returns true once if a runtime STA -> AP transition requires restarting WiFiServer.
    bool consumeServerRestartNeeded();

    // Auth check for HTTP :8888: always true in AP mode or when no token is configured;
    // constant-time check against NVS token in STA mode.
    bool isAuthorized(const String &providedToken) const;

    // Save Wi-Fi credentials (and optional token if updateToken=true) to NVS.
    bool saveConfig(const char *ssid, const char *pass, bool updateToken, const char *token);

    // Erase stored Wi-Fi credentials, token, and power-cycle counter from NVS.
    void clearCredentials();

    // Open/close timed ArduinoOTA window (port 3232) in STA mode.
    void enableOtaWindow(uint32_t durationMs = OTA_WINDOW_DEFAULT_MS);
    void disableOtaWindow();
    bool isOtaOpen() const;
    uint32_t otaSecondsRemaining() const;

    // Switch boot partition to the alternate OTA slot (e.g. stock v1.7.9) after verifying 0xE9 magic.
    bool rollbackToOtherSlot();

    // Read-only state accessors.
    NetMode mode() const { return m_mode; }
    bool isStaMode() const { return m_mode == NET_STA; }
    bool isApMode() const { return m_mode == NET_AP; }
    bool hasToken() const { return m_token[0] != '\0'; }
    const char *apSsid() const { return m_apSsid; }
    const char *savedSsid() const { return m_ssid; }
    const char *apReason() const { return m_apReason; }
    const char *runningSlotLabel() const;
    const char *otherSlotLabel() const;
    bool otherSlotValid() const;

    // Writes `"net":{...}` JSON fragment (without outer braces) into buf. Never leaks password/token.
    int statusJsonFragment(char *buf, size_t len) const;

    // Serves offline HTML Wi-Fi / Recovery / Rollback page on GET /wifi.
    void serveWifiSetupPage(class WiFiClient &client) const;

    // Scans nearby 2.4 GHz Wi-Fi networks and serves deduplicated JSON on GET /wifi/scan.
    void serveWifiScanJson(class WiFiClient &client, bool allowCors);

private:
    void startApMode(const char *reason, RGBLEDs &leds);
    bool tryStaConnect(RGBLEDs &leds, void (*pollButtonCb)());
    static void jsonEscape(const char *in, char *out, size_t outLen);

    NetMode m_mode;
    char m_apSsid[20];
    char m_ssid[33];
    char m_pass[65];
    char m_token[65];
    char m_apReason[32];
    uint8_t m_pcyc;
    bool m_pcycDirty;
    bool m_serverRestartNeeded;
    uint32_t m_staLostSince;
    uint32_t m_otaWindowUntil;
};
