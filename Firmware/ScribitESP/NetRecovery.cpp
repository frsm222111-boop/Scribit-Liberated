#include "NetRecovery.hpp"

#include <WiFi.h>
#include <Preferences.h>
#include <esp_system.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <string.h>

static const char *NVS_NS = "netcfg";

// Minimal offline recovery & Wi-Fi configuration page stored in flash (PROGMEM).
// Works directly from phone/laptop when connected to ScribIt-af1850 AP (192.168.240.1:8888/wifi).
static const char WIFI_PAGE_HTML[] PROGMEM = R"HTML(<!doctype html>
<html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Scribit Wi-Fi & Recovery</title>
<style>
body{font-family:system-ui,sans-serif;background:#111827;color:#f3f4f6;margin:0;padding:16px;max-width:520px}
.card{background:#1f2937;border:1px solid #374151;border-radius:10px;padding:16px;margin-bottom:14px}
h1{font-size:1.2rem;margin:0 0 10px}h2{font-size:1rem;margin:0 0 8px;color:#93c5fd}
label{display:block;font-size:.85rem;margin:8px 0 4px;color:#d1d5db}
input{width:100%;box-sizing:border-box;padding:9px;border-radius:6px;border:1px solid #4b5563;background:#111827;color:#fff}
button{margin-top:10px;padding:10px 14px;border:0;border-radius:6px;font-weight:600;cursor:pointer;color:#fff;background:#2563eb}
button.warn{background:#b45309}button.danger{background:#dc2626}
pre{background:#0b1020;padding:10px;border-radius:6px;overflow:auto;font-size:.8rem}
#msg{margin-top:10px;font-size:.9rem;color:#6ee7b7}
</style></head><body>
<h1>Scribit Wi-Fi &amp; Recovery</h1>
<div class="card"><h2>Status</h2><pre id="st">Loading...</pre></div>
<div class="card"><h2>Connect to Local Wi-Fi (STA)</h2>
<label>SSID (2.4 GHz)</label><input id="ssid" maxlength="32" placeholder="YourHomeWiFi">
<label>Wi-Fi Password</label><input id="pass" type="password" maxlength="64">
<label>API Token (optional, leave blank to keep current)</label><input id="tok" type="password" maxlength="64">
<button onclick="saveWifi()">Save &amp; Reboot</button>
<button class="warn" onclick="clearWifi()">Clear Wi-Fi (AP Only)</button>
<div id="msg"></div></div>
<div class="card"><h2>Firmware Slot Rollback</h2>
<p style="font-size:.85rem;color:#d1d5db;margin:0 0 8px">Switch boot slot back to the previous firmware partition (e.g. stock v1.7.9) without reflashing.</p>
<button class="danger" onclick="rollback()">Rollback to Alternate Slot</button></div>
<script>
async function refresh(){
  try{const r=await fetch('/wifi/status');const j=await r.json();
    const info=j.net||j;
    document.getElementById('st').textContent=JSON.stringify(info,null,2);
    if(info.saved_ssid&&!document.getElementById('ssid').value)document.getElementById('ssid').value=info.saved_ssid;
  }catch(e){document.getElementById('st').textContent='Error: '+e;}
}
async function postJson(u,b){
  const r=await fetch(u,{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(b)});
  const t=await r.text();document.getElementById('msg').textContent=r.status+': '+t;
}
function saveWifi(){
  const body={ssid:document.getElementById('ssid').value.trim(),password:document.getElementById('pass').value};
  const tok=document.getElementById('tok').value;if(tok)body.token=tok;
  if(!body.ssid){document.getElementById('msg').textContent='SSID required';return;}
  postJson('/wifi/config',body);
}
function clearWifi(){if(confirm('Clear saved Wi-Fi and reboot to AP mode?'))postJson('/wifi/config',{clear:true});}
function rollback(){if(confirm('Switch boot partition to alternate firmware slot and reboot?'))postJson('/rollback',{confirm:'rollback'});}
refresh();
</script></body></html>
)HTML";

NetRecovery::NetRecovery()
    : m_mode(NET_AP),
      m_pcyc(0),
      m_pcycDirty(false),
      m_serverRestartNeeded(false),
      m_staLostSince(0),
      m_otaWindowUntil(0)
{
    m_apSsid[0] = '\0';
    m_ssid[0] = '\0';
    m_pass[0] = '\0';
    m_token[0] = '\0';
    m_apReason[0] = '\0';
}

void NetRecovery::begin(const uint8_t mac[6], RGBLEDs &leds, void (*pollButtonCb)())
{
    snprintf(m_apSsid, sizeof(m_apSsid), "ScribIt-%.2x%.2x%.2x", mac[3], mac[4], mac[5]);

    Preferences prefs;
    if (prefs.begin(NVS_NS, false))
    {
        prefs.getString("ssid", m_ssid, sizeof(m_ssid));
        prefs.getString("pass", m_pass, sizeof(m_pass));
        prefs.getString("token", m_token, sizeof(m_token));
        m_pcyc = prefs.getUChar("pcyc", 0);

        // Layer 4: ONLY count physical power-on cycles (smart plug OFF -> ON).
        // Deliberate software restarts and ArduinoOTA WDT reboots never increment this.
        esp_reset_reason_t rr = esp_reset_reason();
        if (rr == ESP_RST_POWERON)
        {
            if (m_pcyc < 10)
                m_pcyc++;
            prefs.putUChar("pcyc", m_pcyc);
            m_pcycDirty = true;
        }
        else
        {
            if (m_pcyc != 0)
                prefs.putUChar("pcyc", 0);
            m_pcyc = 0;
            m_pcycDirty = false;
        }
        prefs.end();
    }

    // Layer 4b: 5+ rapid power cycles -> instant rollback to alternate OTA slot (stock v1.7.9)
    if (m_pcyc >= POWER_CYCLE_ROLLBACK_COUNT)
    {
        if (prefs.begin(NVS_NS, false))
        {
            prefs.putUChar("pcyc", 0);
            prefs.end();
        }
        m_pcyc = 0;
        m_pcycDirty = false;

        for (int i = 0; i < 3; i++)
        {
            leds.setColor(255, 0, 255);
            delay(200);
            leds.setColor(0, 0, 0);
            delay(150);
        }
        if (rollbackToOtherSlot())
        {
            delay(250);
            ESP.restart();
            return;
        }
        // If alternate slot isn't bootable, fall safely into Recovery AP mode instead.
        startApMode("rollback_unavailable", leds);
        return;
    }

    // Layer 4a: 3-4 rapid power cycles -> force Recovery AP + OTA mode without erasing credentials
    if (m_pcyc >= POWER_CYCLE_AP_COUNT)
    {
        leds.doubleBlink(0, 255, 255, 0.4);
        startApMode("power_cycle_rescue", leds);
        return;
    }

    // No saved Wi-Fi SSID yet -> boot straight into AP mode (192.168.240.1:8888)
    if (m_ssid[0] == '\0')
    {
        startApMode("no_wifi_config", leds);
        return;
    }

    // Saved SSID exists -> attempt STA connect with Layer 1 20s automatic AP fallback
    if (!tryStaConnect(leds, pollButtonCb))
    {
        startApMode("sta_boot_timeout", leds);
    }
}

bool NetRecovery::tryStaConnect(RGBLEDs &leds, void (*pollButtonCb)())
{
    leds.blink(0, 0, 255, 2);

    WiFi.persistent(false);
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);
    WiFi.setAutoReconnect(true);
    WiFi.setHostname(m_apSsid);
    WiFi.begin(m_ssid, m_pass[0] ? m_pass : nullptr);

    uint32_t startMs = millis();
    while (WiFi.status() != WL_CONNECTED && (millis() - startMs) < STA_BOOT_TIMEOUT_MS)
    {
        if (pollButtonCb)
            pollButtonCb();
        delay(50);
    }

    if (WiFi.status() == WL_CONNECTED)
    {
        m_mode = NET_STA;
        m_apReason[0] = '\0';
        m_staLostSince = 0;
        m_otaWindowUntil = 0;
        // Lock down ArduinoOTA port 3232 while on shared VLAN 50; reopen via authenticated /ota/enable
        g_otaAllowed = false;
        leds.doubleBlink(0, 255, 0, 0.4);
        delay(400);
        return true;
    }

    WiFi.disconnect(true, false);
    return false;
}

void NetRecovery::startApMode(const char *reason, RGBLEDs &leds)
{
    (void)leds;
    bool wasSta = (m_mode == NET_STA);

    WiFi.persistent(false);
    WiFi.disconnect(true, false);
    WiFi.mode(WIFI_AP);
    delay(50);
    WiFi.softAPConfig(IPAddress(192, 168, 240, 1), IPAddress(192, 168, 240, 1), IPAddress(255, 255, 255, 0));
    WiFi.softAP(m_apSsid, nullptr);

    m_mode = NET_AP;
    strlcpy(m_apReason, reason ? reason : "ap_mode", sizeof(m_apReason));
    m_staLostSince = 0;
    m_otaWindowUntil = 0;
    // Keep ArduinoOTA port 3232 open in AP Recovery Mode so espota.py always works
    g_otaAllowed = true;
    if (wasSta)
        m_serverRestartNeeded = true;
}

void NetRecovery::loop(bool isIdle, RGBLEDs &leds)
{
    uint32_t now = millis();

    // Clear rapid-power-cycle counter after 15s healthy uptime
    if (m_pcycDirty && now >= POWER_CYCLE_CLEAR_MS)
    {
        Preferences prefs;
        if (prefs.begin(NVS_NS, false))
        {
            prefs.putUChar("pcyc", 0);
            prefs.end();
        }
        m_pcyc = 0;
        m_pcycDirty = false;
    }

    // Expire timed OTA window in STA mode
    if (m_mode == NET_STA && m_otaWindowUntil != 0 && (int32_t)(now - m_otaWindowUntil) >= 0)
    {
        g_otaAllowed = false;
        m_otaWindowUntil = 0;
    }

    // Layer 2: Idle runtime STA disconnect watchdog -> automatic fallback to ScribIt-af1850 AP
    if (m_mode == NET_STA)
    {
        if (WiFi.status() == WL_CONNECTED)
        {
            m_staLostSince = 0;
        }
        else
        {
            if (m_staLostSince == 0)
            {
                m_staLostSince = now;
            }
            else if (isIdle && (now - m_staLostSince) >= STA_IDLE_LOST_MS)
            {
                startApMode("sta_idle_lost", leds);
            }
        }
    }
}

bool NetRecovery::consumeServerRestartNeeded()
{
    if (!m_serverRestartNeeded)
        return false;
    m_serverRestartNeeded = false;
    return true;
}

bool NetRecovery::isAuthorized(const String &providedToken) const
{
    // Recovery AP mode is always unlocked so local /wifi setup & recovery can never lock you out
    if (m_mode != NET_STA)
        return true;
    // Backwards-compatible when no API token has been set yet
    if (m_token[0] == '\0')
        return true;

    size_t expectedLen = strlen(m_token);
    size_t gotLen = providedToken.length();
    uint8_t diff = (expectedLen == gotLen) ? 0 : 1;
    const char *gotPtr = providedToken.c_str();
    size_t maxLen = expectedLen > gotLen ? expectedLen : gotLen;
    for (size_t i = 0; i < maxLen; i++)
    {
        uint8_t a = (i < expectedLen) ? (uint8_t)m_token[i] : 0;
        uint8_t b = (i < gotLen) ? (uint8_t)gotPtr[i] : 0;
        diff |= (a ^ b);
    }
    return diff == 0;
}

bool NetRecovery::saveConfig(const char *ssid, const char *pass, bool updateToken, const char *token)
{
    if (!ssid || ssid[0] == '\0')
        return false;

    Preferences prefs;
    if (!prefs.begin(NVS_NS, false))
        return false;

    char cleanSsid[33];
    char cleanPass[65];
    strlcpy(cleanSsid, ssid, sizeof(cleanSsid));
    strlcpy(cleanPass, pass ? pass : "", sizeof(cleanPass));

    prefs.putString("ssid", cleanSsid);
    prefs.putString("pass", cleanPass);
    if (updateToken)
    {
        char cleanTok[65];
        strlcpy(cleanTok, token ? token : "", sizeof(cleanTok));
        prefs.putString("token", cleanTok);
        strlcpy(m_token, cleanTok, sizeof(m_token));
    }
    prefs.putUChar("pcyc", 0);
    prefs.end();

    strlcpy(m_ssid, cleanSsid, sizeof(m_ssid));
    strlcpy(m_pass, cleanPass, sizeof(m_pass));
    return true;
}

void NetRecovery::clearCredentials()
{
    Preferences prefs;
    if (prefs.begin(NVS_NS, false))
    {
        prefs.clear();
        prefs.end();
    }
    m_ssid[0] = '\0';
    m_pass[0] = '\0';
    m_token[0] = '\0';
    m_pcyc = 0;
    m_pcycDirty = false;
}

void NetRecovery::enableOtaWindow(uint32_t durationMs)
{
    if (durationMs < 10000)
        durationMs = 10000;
    if (durationMs > 900000)
        durationMs = 900000; // cap at 15 minutes
    g_otaAllowed = true;
    m_otaWindowUntil = (m_mode == NET_STA) ? (millis() + durationMs) : 0;
}

void NetRecovery::disableOtaWindow()
{
    if (m_mode == NET_STA)
    {
        g_otaAllowed = false;
        m_otaWindowUntil = 0;
    }
}

bool NetRecovery::isOtaOpen() const
{
    return g_otaAllowed;
}

uint32_t NetRecovery::otaSecondsRemaining() const
{
    if (!g_otaAllowed)
        return 0;
    if (m_mode != NET_STA || m_otaWindowUntil == 0)
        return 0;
    int32_t rem = (int32_t)(m_otaWindowUntil - millis());
    return rem > 0 ? (uint32_t)(rem / 1000) : 0;
}

const char *NetRecovery::runningSlotLabel() const
{
    const esp_partition_t *p = esp_ota_get_running_partition();
    return (p && p->label[0]) ? p->label : "unknown";
}

const char *NetRecovery::otherSlotLabel() const
{
    const esp_partition_t *p = esp_ota_get_next_update_partition(NULL);
    return (p && p->label[0]) ? p->label : "none";
}

bool NetRecovery::otherSlotValid() const
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *other = esp_ota_get_next_update_partition(NULL);
    if (!other || other == running)
        return false;
    uint8_t magic = 0;
    return (esp_partition_read(other, 0, &magic, 1) == ESP_OK && magic == 0xE9);
}

bool NetRecovery::rollbackToOtherSlot()
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *other = esp_ota_get_next_update_partition(NULL);
    if (!other || other == running)
        return false;
    uint8_t magic = 0;
    if (esp_partition_read(other, 0, &magic, 1) != ESP_OK || magic != 0xE9)
        return false;
    return esp_ota_set_boot_partition(other) == ESP_OK;
}

void NetRecovery::jsonEscape(const char *in, char *out, size_t outLen)
{
    if (!out || outLen == 0)
        return;
    size_t j = 0;
    if (in)
    {
        for (size_t i = 0; in[i] && j + 2 < outLen; i++)
        {
            unsigned char c = (unsigned char)in[i];
            if (c < 0x20)
                continue;
            if (c == '"' || c == '\\')
            {
                out[j++] = '\\';
                out[j++] = (char)c;
            }
            else
            {
                out[j++] = (char)c;
            }
        }
    }
    out[j] = '\0';
}

int NetRecovery::statusJsonFragment(char *buf, size_t len) const
{
    char escSsid[68];
    char escSaved[68];
    char escReason[48];

    const char *activeSsid = (m_mode == NET_STA) ? m_ssid : m_apSsid;
    jsonEscape(activeSsid, escSsid, sizeof(escSsid));
    jsonEscape(m_ssid, escSaved, sizeof(escSaved));
    jsonEscape(m_apReason, escReason, sizeof(escReason));

    IPAddress ip = (m_mode == NET_STA) ? WiFi.localIP() : WiFi.softAPIP();
    char ipStr[20];
    snprintf(ipStr, sizeof(ipStr), "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);

    int rssi = (m_mode == NET_STA && WiFi.status() == WL_CONNECTED) ? (int)WiFi.RSSI() : 0;

    return snprintf(
        buf,
        len,
        "\"net\":{\"mode\":\"%s\",\"ssid\":\"%s\",\"saved_ssid\":\"%s\",\"ip\":\"%s\","
        "\"rssi\":%d,\"ap_reason\":\"%s\",\"token_set\":%s,\"ota_open\":%s,\"ota_sec\":%u,"
        "\"slot\":\"%s\",\"other_slot\":\"%s\",\"rollback_ready\":%s}",
        (m_mode == NET_STA) ? "sta" : "ap",
        escSsid,
        escSaved,
        ipStr,
        rssi,
        escReason,
        hasToken() ? "true" : "false",
        isOtaOpen() ? "true" : "false",
        (unsigned)otaSecondsRemaining(),
        runningSlotLabel(),
        otherSlotLabel(),
        otherSlotValid() ? "true" : "false");
}

void NetRecovery::serveWifiSetupPage(WiFiClient &client) const
{
    size_t total = strlen_P(WIFI_PAGE_HTML);
    client.printf(
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/html; charset=utf-8\r\n"
        "Content-Length: %u\r\n"
        "Cache-Control: no-store\r\n\r\n",
        (unsigned)total);

    uint8_t chunk[256];
    size_t off = 0;
    while (off < total)
    {
        size_t n = total - off;
        if (n > sizeof(chunk))
            n = sizeof(chunk);
        memcpy_P(chunk, WIFI_PAGE_HTML + off, n);
        client.write(chunk, n);
        off += n;
    }
}

void NetRecovery::serveWifiScanJson(WiFiClient &client, bool allowCors)
{
    struct NetEntry
    {
        char ssid[33];
        int32_t rssi;
        int32_t ch;
        bool open;
    };
    static const int MAX_NETS = 15;
    NetEntry nets[MAX_NETS];
    int count = 0;

    int n = WiFi.scanNetworks(false, false, false, 150);
    if (n > 0)
    {
        for (int i = 0; i < n; i++)
        {
            String s = WiFi.SSID(i);
            if (s.length() == 0)
                continue; // skip hidden SSIDs
            int32_t rssi = WiFi.RSSI(i);
            int32_t ch = WiFi.channel(i);
            bool isOpen = (WiFi.encryptionType(i) == WIFI_AUTH_OPEN);

            // Deduplicate by SSID, keeping strongest RSSI
            int dup = -1;
            for (int j = 0; j < count; j++)
            {
                if (strncmp(nets[j].ssid, s.c_str(), sizeof(nets[j].ssid)) == 0)
                {
                    dup = j;
                    break;
                }
            }
            if (dup >= 0)
            {
                if (rssi > nets[dup].rssi)
                {
                    nets[dup].rssi = rssi;
                    nets[dup].ch = ch;
                    nets[dup].open = isOpen;
                }
            }
            else if (count < MAX_NETS)
            {
                strlcpy(nets[count].ssid, s.c_str(), sizeof(nets[count].ssid));
                nets[count].rssi = rssi;
                nets[count].ch = ch;
                nets[count].open = isOpen;
                count++;
            }
        }
    }
    WiFi.scanDelete();

    // WiFi.scanNetworks() enables STA briefly; return cleanly to pure AP mode if in AP recovery
    if (m_mode == NET_AP)
    {
        WiFi.enableSTA(false);
    }

    // Sort strongest RSSI first
    for (int i = 0; i < count; i++)
    {
        for (int j = i + 1; j < count; j++)
        {
            if (nets[j].rssi > nets[i].rssi)
            {
                NetEntry tmp = nets[i];
                nets[i] = nets[j];
                nets[j] = tmp;
            }
        }
    }

    client.println("HTTP/1.1 200 OK");
    client.println("Content-Type: application/json");
    client.println("Cache-Control: no-store");
    if (allowCors)
        client.println("Access-Control-Allow-Origin: *");
    client.println();
    client.print("{\"networks\":[");
    for (int i = 0; i < count; i++)
    {
        char esc[68];
        jsonEscape(nets[i].ssid, esc, sizeof(esc));
        if (i > 0)
            client.print(",");
        client.printf("{\"ssid\":\"%s\",\"rssi\":%ld,\"ch\":%ld,\"open\":%s}",
                      esc, (long)nets[i].rssi, (long)nets[i].ch, nets[i].open ? "true" : "false");
    }
    client.println("]}");
}
