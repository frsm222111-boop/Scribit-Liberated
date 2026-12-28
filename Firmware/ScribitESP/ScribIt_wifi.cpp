#include "WiFi.h"
#include "Esp.h"
#include "WiFiServer.h"
#include <esp_system.h>

#include "SIConfig.hpp"
#include "ScribIt.hpp"
#include "FirmwareVersion.h"
#include "web_ui.h"
#include "RebootLog.hpp"

// Why the chip last restarted. Lets the diagnostic report say WHY the ESP rebooted
// (e.g. "brownout" = power dip vs "watchdog"/"crash" = firmware) instead of guessing.
static const char *resetReasonStr()
{
    switch (esp_reset_reason())
    {
    case ESP_RST_POWERON:   return "poweron";     // normal power-up
    case ESP_RST_BROWNOUT:  return "brownout";    // supply voltage sagged (power problem)
    case ESP_RST_TASK_WDT:  return "watchdog_task";
    case ESP_RST_INT_WDT:   return "watchdog_int";
    case ESP_RST_WDT:       return "watchdog";
    case ESP_RST_PANIC:     return "crash";       // firmware exception
    case ESP_RST_SW:        return "software";    // deliberate restart
    case ESP_RST_EXT:       return "external";
    case ESP_RST_DEEPSLEEP: return "deepsleep";
    default:                return "unknown";
    }
}

void replyBadRequest(WiFiClient &client, const char *error, const uint8_t t_ID[6])
{
    client.println("HTTP/1.1 200 OK");
    client.println("Content-type:application/json");
    client.println("Access-Control-Allow-Origin: *");
    client.println("Access-Control-Allow-Methods: POST, GET, OPTIONS, DELETE");
    client.println("Access-Control-Max-Age: 86400");
    client.println("Access-Control-Allow-Headers: Authorization, accesstoken, Content-Type");
    client.println();
    client.printf("{ \"Error\":\" %s\", \"code\":\"%.2x%.2x%.2x%.2x%.2x%.2x\"}", error, t_ID[0], t_ID[1], t_ID[2], t_ID[3], t_ID[4], t_ID[5]);
    client.println();
    client.println();
    client.stop();
}

void replyOK(WiFiClient &client, const uint8_t t_ID[6])
{
    client.println("HTTP/1.1 200 OK");
    client.println("Content-type:application/json");
    client.println("Access-Control-Allow-Origin: *");
    client.println("Access-Control-Allow-Methods: POST, GET, OPTIONS, DELETE");
    client.println("Access-Control-Max-Age: 86400");
    client.println("Access-Control-Allow-Headers: Authorization, accesstoken, Content-Type");
    client.println();
    client.printf("{ \"code\":\"%.2x%.2x%.2x%.2x%.2x%.2x\"}", t_ID[0], t_ID[1], t_ID[2], t_ID[3], t_ID[4], t_ID[5]);
    client.println();
    client.stop();
}

bool ScribIt::connectToWiFi(const char *ssid, const char *pass)
{
    WiFi.begin(ssid, pass);
    uint8_t status = WiFi.waitForConnectResult();
    if (status == WL_CONNECTED)
    {
        return true;
    }
    else
    {
        return false;
    }
}

bool ScribIt::parseWifiConfigJSON(const char *buffer, char *ssid, char *pass)
{
    StaticJsonBuffer<JSON_MAX_LEN> jsonBuffer;
    JsonObject &root = jsonBuffer.parseObject(buffer);
    if (!root.success())
    {
        ssid[0] = 0;
        pass[0] = 0;
        return false;
    }

    //Set-up wifi
    const char *tempSsid = root["ssid"];
    const char *tempPass = root["password"];
    ssid[0] = 0;
    pass[0] = 0;
    //Check parameters---------------------------
    if (tempSsid != nullptr)
    {
        //Copy string safely (ESP-C3)
        strlcpy(ssid, tempSsid, 32);
    }

    if (tempPass != nullptr)
    {
        //Copy string safely (ESP-C3)
        strlcpy(pass, tempPass, 64);
    }

    return tempSsid != nullptr;
}

void ScribIt::configureWifi()
{
    char apSsid[16];
    
    //Create wifi server
    WiFiServer wifiServer(SI_WIFICONFIG_PORT);
    WiFiClient client;

    //Torn off wifi
    WiFi.disconnect(true,false);

#ifdef SI_DEBUG_ESP
    Serial.println("No saved WiFi");
    Serial.printf("Wifi status:%d\n", WiFi.status());
    Serial.println("Known wifi not found. AP created");
#endif
    sprintf(apSsid, SI_AP_SSID, m_ID[3], m_ID[4], m_ID[5]);
    //Set-up soft AP
    WiFi.softAP(apSsid, nullptr);

    wifiServer.begin();

#ifdef SI_DEBUG_ESP
    Serial.print("Wait for client\n");
#endif
//Pulse led
    leds.pulse(255, 255, 255, 1, 1);
    //Loop until wifi configured or gcode test requested
    while (!(m_testMode=isTestGcodeRequested()))
    {
        //Ask new client if none from before
        if (!client)
            client = wifiServer.available();

        //If any client
        if (client)
        {
            uint16_t len = 0;
            while (client.available() > 0)
            {
                String s = client.readStringUntil('\n');

                //Parse content length
                if (s.indexOf("Content-Length:") >= 0)
                {
                    len = s.substring(s.indexOf(" ") + 1).toInt();
#ifdef SI_DEBUG_ESP
                    Serial.printf("Content Len=%d\n", len);
#endif
                }
                //Header terminated
                if (s.length() <= 1)
                {
                    //Check body
                    if (len == 0)
                    {
                        replyBadRequest(client, "No body", m_ID);
                    }
                    else if (len > JSON_MAX_LEN)
                    {
                        replyBadRequest(client, "JSON too long", m_ID);
                    }
                    else
                    {
                        //Parse body---------------------------------
                        char buffer[len + 1] = {};
                        client.readBytes(buffer, len);
#ifdef SI_DEBUG_ESP
                        Serial.printf("Body: %s\n", buffer);
#endif
                        char ssid[32];
                        char pass[64];
                        bool status = parseWifiConfigJSON(buffer, ssid, pass);

                        if (!status) //If any parsing error
                        {
                            if (ssid[0] == 0)
                                replyBadRequest(client, "SSID missing", m_ID);
                            else if (pass[0] == 0)
                                replyBadRequest(client, "pwd missing", m_ID);
                            else
                                replyBadRequest(client, "JSON format error", m_ID);
                        }
                        else
                        {
                            //Set-up wifi

#ifdef SI_DEBUG_ESP
                            Serial.printf("Connecting to: %s : %s\n", ssid, pass);
                            Serial.print("IP: ");
                            Serial.println(WiFi.localIP());
#endif
                            replyOK(client, m_ID);
                            leds.doubleBlink(255, 255, 255, 0.5);

                            status = connectToWiFi(ssid, pass);
                            if (status)
                            {
#ifdef SI_DEBUG_ESP
                                Serial.println("Connected.");
#endif
                                leds.setColor(0, 255, 0);
                                delay(500);
                                //Kill AP
                                wifiServer.stop();
                                WiFi.softAPdisconnect();
                                //Restart ESP to avoid trouble
                                ESP.restart();
                                return;
                            }
                            else
                            {
#ifdef SI_DEBUG_ESP
                                Serial.println("Unable to connect to wi-fi.");
#endif
                                //Turn led red for 2 sec
                                leds.setColor(255, 0, 0);
                                delay(2000);
                            }

                            //Blink led
                            leds.pulse(255, 255, 255, 1, 1);
                        }
                    }
                }
            }
        }
    }
}

static uint32_t readHttpBody(WiFiClient &client, uint32_t contentLen, char *outBuf, size_t maxBytes)
{
    uint32_t toRead = contentLen;
    if (toRead > maxBytes)
        toRead = (uint32_t)maxBytes;
    uint32_t bytesRead = 0;
    uint32_t lastRx = millis();
    while (bytesRead < toRead && (millis() - lastRx) < 150)
    {
        if (client.available())
        {
            int c = client.read();
            if (c >= 0)
            {
                outBuf[bytesRead++] = (char)c;
                lastRx = millis();
            }
        }
        else
        {
            delay(1);
        }
    }
    outBuf[bytesRead] = '\0';
    return bytesRead;
}

static void replyJsonStatus(WiFiClient &client, const char *httpStatus, const char *jsonBody, bool allowCors)
{
    client.printf("HTTP/1.1 %s\r\nContent-Type: application/json\r\nCache-Control: no-store\r\n", httpStatus);
    if (allowCors)
        client.print("Access-Control-Allow-Origin: *\r\n");
    client.print("\r\n");
    client.println(jsonBody);
}

void ScribIt::handleHTTPRequests()
{
    WiFiClient client = m_localServer->available();
    if (!client)
        return;

    //Wait for data
    uint32_t timeout = millis();
    while (!client.available() && millis() - timeout < 1000)
    {
        delay(1);
    }

    if (!client.available())
    {
        client.stop();
        return;
    }

    //Read request line
    String reqLine = client.readStringUntil('\n');
    String method = "";
    String path = "";

    //Parse method and path
    int firstSpace = reqLine.indexOf(' ');
    int secondSpace = reqLine.indexOf(' ', firstSpace + 1);
    if (firstSpace > 0 && secondSpace > firstSpace)
    {
        method = reqLine.substring(0, firstSpace);
        path = reqLine.substring(firstSpace + 1, secondSpace);
    }

    //Split off any query string (e.g. /gcode?n=123) so route matching stays clean
    String query = "";
    int qMark = path.indexOf('?');
    if (qMark >= 0)
    {
        query = path.substring(qMark + 1);
        path = path.substring(0, qMark);
    }

    //Read headers (case-insensitive Content-Length & X-Scribit-Token, capped at 32 headers)
    uint32_t contentLen = 0;
    String reqToken = "";
    uint8_t hdrCount = 0;
    while (client.available() && hdrCount < 32)
    {
        String line = client.readStringUntil('\n');
        hdrCount++;
        line.trim();
        if (line.length() == 0)
            break; //End of headers
        int colon = line.indexOf(':');
        if (colon > 0)
        {
            String hName = line.substring(0, colon);
            String hVal = line.substring(colon + 1);
            hName.trim();
            hVal.trim();
            if (hName.equalsIgnoreCase("Content-Length"))
            {
                long v = hVal.toInt();
                contentLen = (v > 0) ? (uint32_t)v : 0;
            }
            else if (hName.equalsIgnoreCase("X-Scribit-Token"))
            {
                reqToken = hVal;
            }
        }
    }

    bool allowCors = net.isApMode();

    //In STA mode with an API token configured, protect all control/management endpoints.
    //AP Recovery Mode is always unlocked so local /wifi setup & rollback can never lock you out.
    bool requiresAuth = (method == "POST") || (path == "/samd") || (path == "/wifi/scan");
    if (requiresAuth && !net.isAuthorized(reqToken))
    {
        replyJsonStatus(client, "401 Unauthorized", "{\"error\":\"Unauthorized\"}", allowCors);
        client.stop();
        return;
    }

    //Route requests
    if ((path == "/status" || path == "/api/status") && method == "GET")
    {
        //Return device status + reboot log + network/recovery info (never secrets)
        const char *stateStr = "UNKNOWN";
        switch (m_state)
        {
        case SI_IDLE:
            stateStr = "IDLE";
            break;
        case SI_PRINTING:
            stateStr = "PRINTING";
            break;
        case SI_ERASING:
            stateStr = "ERASING";
            break;
        case SI_BOOT:
            stateStr = "BOOT";
            break;
        case SI_ERROR:
            stateStr = "ERROR";
            break;
        default:
            break;
        }

        //Get pause state
        PausedState ps = sm.getPausedState();
        const char *pauseStr = "running";
        if (ps == SIPS_PAUSED)
            pauseStr = "paused";
        else if (ps == SIPS_REQUESTED)
            pauseStr = "pausing";

        client.println("HTTP/1.1 200 OK");
        client.println("Content-Type: application/json");
        client.println("Cache-Control: no-store");
        if (allowCors)
            client.println("Access-Control-Allow-Origin: *");
        char rb[320];
        RebootLog::json(rb, sizeof(rb));
        char netJson[360];
        net.statusJsonFragment(netJson, sizeof(netJson));
        client.println();
        client.printf("{\"state\":\"%s\",\"paused\":\"%s\",\"id\":\"%.2x%.2x%.2x%.2x%.2x%.2x\",\"version\":\"%s\",\"samd\":\"%s\",\"reset\":\"%s\",%s,%s}\n",
                      stateStr, pauseStr, m_ID[0], m_ID[1], m_ID[2], m_ID[3], m_ID[4], m_ID[5], FIRMWARE_VERSION,
                      m_samdSynced ? "ok" : "not_detected", resetReasonStr(), rb, netJson);
    }
    else if (path == "/wifi" && method == "GET")
    {
        net.serveWifiSetupPage(client);
    }
    else if (path == "/wifi/status" && method == "GET")
    {
        char netJson[360];
        net.statusJsonFragment(netJson, sizeof(netJson));
        client.println("HTTP/1.1 200 OK");
        client.println("Content-Type: application/json");
        client.println("Cache-Control: no-store");
        if (allowCors)
            client.println("Access-Control-Allow-Origin: *");
        client.println();
        client.printf("{%s}\n", netJson);
    }
    else if (path == "/wifi/scan" && method == "GET")
    {
        if (m_state != SI_IDLE)
        {
            replyJsonStatus(client, "409 Conflict", "{\"error\":\"Cannot scan Wi-Fi while busy\"}", allowCors);
        }
        else
        {
            net.serveWifiScanJson(client, allowCors);
        }
    }
    else if (path == "/wifi/config" && method == "POST")
    {
        if (contentLen == 0 || contentLen > 320)
        {
            replyJsonStatus(client, "400 Bad Request", "{\"error\":\"Invalid JSON length\"}", allowCors);
        }
        else
        {
            char bodyBuf[321];
            readHttpBody(client, contentLen, bodyBuf, 320);
            StaticJsonBuffer<384> jb;
            JsonObject &root = jb.parseObject(bodyBuf);
            if (!root.success())
            {
                replyJsonStatus(client, "400 Bad Request", "{\"error\":\"Invalid JSON\"}", allowCors);
            }
            else if (root.containsKey("clear") && root["clear"].as<bool>())
            {
                net.clearCredentials();
                replyJsonStatus(client, "200 OK", "{\"status\":\"cleared\",\"rebooting\":true}", allowCors);
                client.stop();
                delay(350);
                ESP.restart();
                return;
            }
            else
            {
                const char *newSsid = root["ssid"];
                const char *newPass = root.containsKey("password") ? root["password"].as<const char *>() : "";
                bool hasTok = root.containsKey("token");
                const char *newTok = hasTok ? root["token"].as<const char *>() : "";
                if (!newSsid || strlen(newSsid) == 0 || strlen(newSsid) > 32)
                {
                    replyJsonStatus(client, "400 Bad Request", "{\"error\":\"Valid SSID (1-32 chars) required\"}", allowCors);
                }
                else if (newPass && strlen(newPass) > 64)
                {
                    replyJsonStatus(client, "400 Bad Request", "{\"error\":\"Password too long (max 64)\"}", allowCors);
                }
                else if (hasTok && newTok && strlen(newTok) > 64)
                {
                    replyJsonStatus(client, "400 Bad Request", "{\"error\":\"Token too long (max 64)\"}", allowCors);
                }
                else if (net.saveConfig(newSsid, newPass ? newPass : "", hasTok, newTok ? newTok : ""))
                {
                    replyJsonStatus(client, "200 OK", "{\"status\":\"saved\",\"rebooting\":true}", allowCors);
                    client.stop();
                    delay(350);
                    ESP.restart();
                    return;
                }
                else
                {
                    replyJsonStatus(client, "500 Internal Server Error", "{\"error\":\"NVS save failed\"}", allowCors);
                }
            }
        }
    }
    else if (path == "/ota/enable" && method == "POST")
    {
        uint32_t seconds = 300;
        if (contentLen > 0 && contentLen <= 128)
        {
            char bodyBuf[129];
            readHttpBody(client, contentLen, bodyBuf, 128);
            StaticJsonBuffer<192> jb;
            JsonObject &root = jb.parseObject(bodyBuf);
            if (root.success() && root.containsKey("seconds"))
            {
                long s = root["seconds"].as<long>();
                if (s >= 10 && s <= 900)
                    seconds = (uint32_t)s;
            }
        }
        net.enableOtaWindow(seconds * 1000UL);
        char resp[160];
        snprintf(resp, sizeof(resp), "{\"status\":\"ota_enabled\",\"seconds\":%u,\"slot\":\"%s\"}",
                 (unsigned)seconds, net.runningSlotLabel());
        replyJsonStatus(client, "200 OK", resp, allowCors);
    }
    else if (path == "/ota/disable" && method == "POST")
    {
        net.disableOtaWindow();
        replyJsonStatus(client, "200 OK", "{\"status\":\"ota_disabled\"}", allowCors);
    }
    else if (path == "/rollback" && method == "POST")
    {
        bool confirmed = false;
        if (contentLen > 0 && contentLen <= 128)
        {
            char bodyBuf[129];
            readHttpBody(client, contentLen, bodyBuf, 128);
            StaticJsonBuffer<192> jb;
            JsonObject &root = jb.parseObject(bodyBuf);
            if (root.success())
            {
                const char *c = root["confirm"];
                if (c && strcmp(c, "rollback") == 0)
                    confirmed = true;
            }
        }
        if (!confirmed)
        {
            replyJsonStatus(client, "400 Bad Request", "{\"error\":\"Must pass {\\\"confirm\\\":\\\"rollback\\\"}\"}", allowCors);
        }
        else if (!net.otherSlotValid())
        {
            replyJsonStatus(client, "409 Conflict", "{\"error\":\"No valid alternate firmware slot available\"}", allowCors);
        }
        else
        {
            const char *target = net.otherSlotLabel();
            if (net.rollbackToOtherSlot())
            {
                char resp[128];
                snprintf(resp, sizeof(resp), "{\"status\":\"rolling_back\",\"target_slot\":\"%s\"}", target);
                replyJsonStatus(client, "200 OK", resp, allowCors);
                client.stop();
                delay(350);
                ESP.restart();
                return;
            }
            replyJsonStatus(client, "500 Internal Server Error", "{\"error\":\"Failed switching boot partition\"}", allowCors);
        }
    }
    else if (path == "/upload" && method == "POST")
    {
        //Upload g-code file
        if (contentLen == 0 || contentLen > 1024 * 1024) //Max 1MB
        {
            client.println("HTTP/1.1 400 Bad Request");
            client.println("Content-Type: application/json");
            client.println();
            client.println("{\"error\":\"Invalid content length\"}");
        }
        else if (m_state != SI_IDLE)
        {
            client.println("HTTP/1.1 409 Conflict");
            client.println("Content-Type: application/json");
            client.println();
            client.println("{\"error\":\"Device not idle\"}");
        }
        else
        {
            // Stream uploaded G-code directly to SPIFFS in 512B chunks (fixes uint16_t wrap & heap OOM, ESP-H2)
            SPIFFS.remove(SI_TEMPORARY_GCODE_PATH);
            File outFile = SPIFFS.open(SI_TEMPORARY_GCODE_PATH, FILE_WRITE);
            if (!outFile)
            {
                replyJsonStatus(client, "500 Internal Server Error", "{\"error\":\"SPIFFS open failed\"}", allowCors);
            }
            else
            {
                uint8_t chunk[512];
                uint32_t bytesRead = 0;
                uint32_t lastRx = millis();
                bool writeOk = true;
                while (bytesRead < contentLen && (millis() - lastRx) < 1000)
                {
                    int avail = client.available();
                    if (avail > 0)
                    {
                        uint32_t want = contentLen - bytesRead;
                        size_t toRead = (size_t)avail;
                        if (toRead > sizeof(chunk)) toRead = sizeof(chunk);
                        if (toRead > want) toRead = (size_t)want;
                        size_t got = client.read(chunk, toRead);
                        if (got > 0)
                        {
                            if (outFile.write(chunk, got) != got)
                            {
                                writeOk = false;
                                break;
                            }
                            bytesRead += (uint32_t)got;
                            lastRx = millis();
                        }
                    }
                    else
                    {
                        delay(1);
                    }
                }
                outFile.close();

                if (writeOk && bytesRead == contentLen)
                {
                    char resp[96];
                    snprintf(resp, sizeof(resp), "{\"status\":\"uploaded\",\"size\":%lu}", (unsigned long)bytesRead);
                    replyJsonStatus(client, "200 OK", resp, allowCors);

                    //Start printing
                    setState(SI_PRINTING);
                    sm.streamLocalFile();
                }
                else
                {
                    SPIFFS.remove(SI_TEMPORARY_GCODE_PATH);
                    replyJsonStatus(client, "500 Internal Server Error", "{\"error\":\"SPIFFS write incomplete\"}", allowCors);
                }
            }
        }
    }
    else if (path == "/pause" && method == "POST")
    {
        //Pause g-code execution
        if (m_state != SI_PRINTING && m_state != SI_ERASING)
        {
            client.println("HTTP/1.1 409 Conflict");
            client.println("Content-Type: application/json");
            client.println();
            client.printf("{\"error\":\"Cannot pause in state %d\"}\n", m_state);
        }
        else
        {
            PausedState ps = sm.getPausedState();
            if (ps != SIPS_RUNNING)
            {
                client.println("HTTP/1.1 409 Conflict");
                client.println("Content-Type: application/json");
                client.println();
                const char *pauseState = (ps == SIPS_PAUSED ? "paused" : "pause requested");
                client.printf("{\"error\":\"Already %s\"}\n", pauseState);
            }
            else
            {
                sm.setPause(true);
                //Stop printing timer
                m_printingTime += millis() - m_startPrintingT;

                client.println("HTTP/1.1 200 OK");
                client.println("Content-Type: application/json");
                client.println();
                client.println("{\"status\":\"paused\"}");
            }
        }
    }
    else if (path == "/resume" && method == "POST")
    {
        //Resume g-code execution
        if (m_state != SI_PRINTING && m_state != SI_ERASING)
        {
            client.println("HTTP/1.1 409 Conflict");
            client.println("Content-Type: application/json");
            client.println();
            client.printf("{\"error\":\"Cannot resume in state %d\"}\n", m_state);
        }
        else
        {
            PausedState ps = sm.getPausedState();
            if (ps == SIPS_RUNNING)
            {
                client.println("HTTP/1.1 409 Conflict");
                client.println("Content-Type: application/json");
                client.println();
                client.println("{\"error\":\"Not paused\"}");
            }
            else
            {
                sm.setPause(false);
                //Restart printing timer
                m_startPrintingT = millis();

                client.println("HTTP/1.1 200 OK");
                client.println("Content-Type: application/json");
                client.println();
                client.println("{\"status\":\"resumed\"}");
            }
        }
    }
    else if (path == "/gcode" && method == "POST")
    {
        // Send raw g-code line directly to serial manager (capped at 110 bytes to prevent currLine[128] overflow, ESP-C1)
        if (contentLen == 0 || contentLen > 110)
        {
            replyJsonStatus(client, "400 Bad Request", "{\"error\":\"Invalid content length (1-110 bytes)\"}", allowCors);
        }
        else
        {
            char gcodeBuf[112];
            uint32_t bytesRead = readHttpBody(client, contentLen, gcodeBuf, 110);
            // Optional idempotency: the browser tags each streamed line with an
            // increasing sequence (?n=NNN). If a request's ack is lost the browser
            // re-sends the SAME seq; we must ack it WITHOUT re-queuing, or a retried
            // relative move would be drawn twice. seq <= last accepted = duplicate.
            long seq = -1;
            if (query.startsWith("n="))
                seq = query.substring(2).toInt();

            const char *status;
            if (seq >= 0 && seq <= sm.lastStreamSeq())
            {
                // Duplicate (already accepted) — ack as queued, do not re-add.
                status = "queued";
            }
            else
            {
                // Breadcrumb the line we're about to handle so a crash here is pinpointed.
                RebootLog::mark("gcode", seq >= 0 ? (uint32_t)seq : 0, gcodeBuf);
                // Report whether the line was accepted so the browser can apply
                // backpressure (the extra-line buffer is small; "full" means retry).
                bool accepted = sm.addLineToStream(gcodeBuf);
                if (accepted && seq >= 0)
                    sm.setLastStreamSeq(seq);   //Advance only on real acceptance
                status = accepted ? "queued" : "full";
            }

            client.println("HTTP/1.1 200 OK");
            client.println("Content-Type: application/json");
            if (allowCors)
                client.println("Access-Control-Allow-Origin: *");
            client.println();
            client.printf("{\"status\":\"%s\",\"len\":%lu}\n", status, (unsigned long)bytesRead);
        }
    }
    else if (path == "/stream/start" && method == "POST")
    {
        // Begin a browser-driven RAM stream (bypasses SPIFFS entirely).
        if (m_state != SI_IDLE)
        {
            client.println("HTTP/1.1 409 Conflict");
            client.println("Content-Type: application/json");
            client.println("Access-Control-Allow-Origin: *");
            client.println();
            client.println("{\"error\":\"Device not idle\"}");
        }
        else
        {
            RebootLog::mark("stream-start", 0, "");   // breadcrumb: a draw just began
            sm.beginRawStream();
            setState(SI_PRINTING);

            client.println("HTTP/1.1 200 OK");
            client.println("Content-Type: application/json");
            client.println("Access-Control-Allow-Origin: *");
            client.println();
            client.println("{\"status\":\"streaming\"}");
        }
    }
    else if (path == "/stream/end" && method == "POST")
    {
        // Browser finished sending; device returns IDLE once the buffer drains.
        RebootLog::mark("idle", 0, "");   // breadcrumb: draw finished cleanly
        sm.endRawStream();

        client.println("HTTP/1.1 200 OK");
        client.println("Content-Type: application/json");
        client.println("Access-Control-Allow-Origin: *");
        client.println();
        client.println("{\"status\":\"ending\"}");
    }
    else if (path == "/samd" && method == "GET")
    {
        // Debug: recent interesting replies from the SAMD21 motion controller.
        // Lets us see how it responds to G101/G100/M777 (pen-select, IMU, errors).
        String log = sm.dumpSamdLog();
        client.println("HTTP/1.1 200 OK");
        client.println("Content-Type: text/plain");
        client.println("Access-Control-Allow-Origin: *");
        client.println();
        client.print(log);
    }
    else if (path == "/stop" && method == "POST")
    {
        sm.stopStream();
        setState(SI_IDLE);

        client.println("HTTP/1.1 200 OK");
        client.println("Content-Type: application/json");
        client.println("Access-Control-Allow-Origin: *");
        client.println();
        client.println("{\"status\":\"stopped\"}");
    }
    else if (path.startsWith("/"))
    {
        // Static file: serve embedded web UI from flash first, then SPIFFS /data/
        String filePath = path;
        if (filePath.indexOf("?") > 0)
            filePath = filePath.substring(0, filePath.indexOf("?"));

        // Map /index.html and bare / to /index.html
        if (filePath == "/" || filePath == "")
            filePath = "/index.html";

        // 1) Embedded web UI (no SPIFFS dependency - see web_ui.h / tools/gen_web_ui.py)
        const EmbeddedFile *ef = findEmbeddedFile(filePath.c_str());
        if (ef != nullptr)
        {
            // Embedded assets are gzip-compressed in flash (see tools/gen_web_ui.py) to fit the
            // OTA app partition; advertise the encoding so the browser inflates them.
            // no-cache => the browser revalidates each load, so a freshly-flashed UI shows up
            // immediately instead of a stale cached copy.
            if (ef->gz)
                client.printf("HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Encoding: gzip\r\nContent-Length: %u\r\nCache-Control: no-cache\r\nAccess-Control-Allow-Origin: *\r\n\r\n",
                              ef->contentType, (unsigned)ef->len);
            else
                client.printf("HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %u\r\nCache-Control: no-cache\r\nAccess-Control-Allow-Origin: *\r\n\r\n",
                              ef->contentType, (unsigned)ef->len);
            // Stream from PROGMEM in chunks
            uint8_t buf[512];
            size_t remaining = ef->len;
            const uint8_t *src = ef->data;
            while (remaining > 0)
            {
                size_t n = remaining < sizeof(buf) ? remaining : sizeof(buf);
                memcpy_P(buf, src, n);
                client.write(buf, n);
                src += n;
                remaining -= n;
            }
        }
        else
        {
            // 2) Fallback: static file from SPIFFS /data/ directory
            String spiffsPath = "/data" + filePath;

            File file = SPIFFS.open(spiffsPath.c_str(), "r");
            if (!file)
            {
                client.println("HTTP/1.1 404 Not Found");
                client.println("Content-Type: text/plain");
                client.println();
                client.println("File not found");
            }
            else
            {
                // Guess content type from extension
                const char *ct = "text/plain";
                if (spiffsPath.endsWith(".html")) ct = "text/html";
                else if (spiffsPath.endsWith(".css"))  ct = "text/css";
                else if (spiffsPath.endsWith(".js"))   ct = "application/javascript";
                else if (spiffsPath.endsWith(".json")) ct = "application/json";
                else if (spiffsPath.endsWith(".png"))   ct = "image/png";
                else if (spiffsPath.endsWith(".jpg") || spiffsPath.endsWith(".jpeg")) ct = "image/jpeg";
                else if (spiffsPath.endsWith(".gif"))  ct = "image/gif";
                else if (spiffsPath.endsWith(".svg"))  ct = "image/svg+xml";
                else if (spiffsPath.endsWith(".ico"))  ct = "image/x-icon";

                client.printf("HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %d\r\n\r\n",
                              ct, file.size());
                client.write((const uint8_t *)file.readString().c_str(), file.size());
                file.close();
            }
        }
    }
    else
    {
        //404 Not found
        client.println("HTTP/1.1 404 Not Found");
        client.println("Content-Type: text/plain");
        client.println();
        client.println("Not Found");
    }

    client.stop();
}
