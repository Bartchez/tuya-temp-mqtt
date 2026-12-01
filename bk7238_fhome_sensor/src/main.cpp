#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Update.h>
#include <PubSubClient.h>
#include <libretiny.h>
#include "secrets.h"

// === Konfiguracja sprzetowa Barex TH01 (T1-CHL / BK7238 + GXHT40) ===
static constexpr uint8_t PIN_I2C_SCL = 24;
static constexpr uint8_t PIN_I2C_SDA = 17;
static constexpr uint8_t GXHT40_ADDR = 0x44;
// Pin wbudowanego przycisku wykryty z /pins: P22 (active LOW)
static constexpr uint8_t PIN_BTN = 22;
// Pin wbudowanej diody LED wykryty z /led: P21 (active HIGH)
static constexpr uint8_t PIN_LED = 21;

// Sektory Flash (RF kalibracja jest na 0x1E3000 - nigdy jej nie ruszamy!)
static constexpr uint32_t STATE_FLASH_ADDR  = 0x1E8000;
static constexpr uint32_t CONFIG_FLASH_ADDR = 0x1E9000;

struct SavedState {
    uint32_t magic;
    int32_t  temp10;
    int32_t  hum;
    uint32_t checksum;
};
static constexpr uint32_t STATE_MAGIC = 0x54483031; // "TH01"

struct SavedConfig {
    uint32_t magic;
    char     wifi_ssid[33];
    char     wifi_pass[65];
    char     mqtt_host[33];
    uint16_t mqtt_port;
    char     mqtt_user[33];
    char     mqtt_pass[33];
    char     dev_name[33];
    uint16_t sleep_sec;      // domyslnie 300 s (5 min)
    uint8_t  delta_temp_x10; // domyslnie 10 (1.0 C)
    uint8_t  delta_hum;      // domyslnie 3 (3 % RH)
    uint8_t  use_static_ip;  // 1 = 192.168.1.149, 0 = DHCP
    uint8_t  ip[4];
    uint8_t  gw[4];
    uint8_t  sn[4];
    uint32_t checksum;
};
static constexpr uint32_t CONFIG_MAGIC = 0x43464734; // "CFG4"

static const char* SERVICE_TOPIC = "fhome/barex_th01/service";

static WiFiClient wifiClient;
static PubSubClient mqtt(wifiClient);
static WebServer server(80);

static SavedConfig cfg;
static bool serviceMode = false;
static bool apConfigMode = false;
static int g_temp10 = 0;
static int g_hum = 0;
static uint32_t lastServiceReadMs = 0;
static uint32_t lastLedBlinkMs = 0;
static bool ledState = false;

static void ledSet(bool on) {
    pinMode(PIN_LED, OUTPUT);
    ledState = on;
    digitalWrite(PIN_LED, on ? HIGH : LOW);
}

static void ledBlink(int count, int onMs, int offMs) {
    for (int i = 0; i < count; i++) {
        ledSet(true);
        delay(onMs);
        ledSet(false);
        if (i + 1 < count) delay(offMs);
    }
}

static String getDeviceMacClean() {
    uint8_t mac[6] = {0};
    WiFi.macAddress(mac);
    char buf[13];
    snprintf(buf, sizeof(buf), "%02x%02x%02x%02x%02x%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return String(buf);
}

static String getCleanDevKey() {
    String s = String(cfg.dev_name);
    s.toLowerCase();
    s.replace(" ", "_");
    s.replace(".", "_");
    if (s.length() == 0) s = "t1h1";
    return s + "_" + getDeviceMacClean();
}

static String getDevUid() {
    return "fhome_" + getCleanDevKey();
}

// ==================== Flash Config & State ====================
static uint32_t calcConfigCrc(const SavedConfig& c) {
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&c);
    size_t len = offsetof(SavedConfig, checksum);
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

static void loadDefaultConfig() {
    memset(&cfg, 0, sizeof(cfg));
    cfg.magic = CONFIG_MAGIC;
    strncpy(cfg.wifi_ssid, WIFI_SSID, sizeof(cfg.wifi_ssid) - 1);
    strncpy(cfg.wifi_pass, WIFI_PASS, sizeof(cfg.wifi_pass) - 1);
    strncpy(cfg.mqtt_host, MQTT_HOST, sizeof(cfg.mqtt_host) - 1);
    cfg.mqtt_port = MQTT_PORT;
    strncpy(cfg.mqtt_user, MQTT_USER, sizeof(cfg.mqtt_user) - 1);
    strncpy(cfg.mqtt_pass, MQTT_PASS, sizeof(cfg.mqtt_pass) - 1);
    strncpy(cfg.dev_name, "T1H1", sizeof(cfg.dev_name) - 1);
    cfg.sleep_sec = 300;
    cfg.delta_temp_x10 = 10;
    cfg.delta_hum = 3;
    cfg.use_static_ip = 0; // DHCP domyslnie, zeby wiele czujnikow nigdy nie mialo kolizji IP
    cfg.ip[0] = 192; cfg.ip[1] = 168; cfg.ip[2] = 1; cfg.ip[3] = 149;
    cfg.gw[0] = 192; cfg.gw[1] = 168; cfg.gw[2] = 1; cfg.gw[3] = 1;
    cfg.sn[0] = 255; cfg.sn[1] = 255; cfg.sn[2] = 255; cfg.sn[3] = 0;
    cfg.checksum = calcConfigCrc(cfg);
}

static void loadConfig() {
    SavedConfig tmp = {};
    lt_flash_read(CONFIG_FLASH_ADDR, reinterpret_cast<uint8_t*>(&tmp), sizeof(tmp));
    if (tmp.magic == CONFIG_MAGIC && tmp.checksum == calcConfigCrc(tmp)) {
        cfg = tmp;
    } else {
        loadDefaultConfig();
    }
}

static void saveConfig() {
    cfg.magic = CONFIG_MAGIC;
    cfg.checksum = calcConfigCrc(cfg);
    lt_flash_erase_block(CONFIG_FLASH_ADDR);
    lt_flash_write(CONFIG_FLASH_ADDR, reinterpret_cast<const uint8_t*>(&cfg), sizeof(cfg));
}

static bool loadSavedState(int& lastTemp10, int& lastHum) {
    SavedState st = {};
    lt_flash_read(STATE_FLASH_ADDR, reinterpret_cast<uint8_t*>(&st), sizeof(st));
    if (st.magic == STATE_MAGIC && st.checksum == (st.magic ^ (uint32_t)st.temp10 ^ (uint32_t)st.hum)) {
        lastTemp10 = st.temp10;
        lastHum = st.hum;
        return true;
    }
    return false;
}

static void saveStateToFlash(int temp10, int hum) {
    SavedState st;
    st.magic = STATE_MAGIC;
    st.temp10 = temp10;
    st.hum = hum;
    st.checksum = st.magic ^ (uint32_t)st.temp10 ^ (uint32_t)st.hum;
    lt_flash_erase_block(STATE_FLASH_ADDR);
    lt_flash_write(STATE_FLASH_ADDR, reinterpret_cast<const uint8_t*>(&st), sizeof(st));
}

// ==================== Software I2C dla GXHT40 ====================
static inline void i2cDelay() { delayMicroseconds(5); }
static void i2cSdaHigh() { pinMode(PIN_I2C_SDA, INPUT_PULLUP); }
static void i2cSdaLow()  { pinMode(PIN_I2C_SDA, OUTPUT); digitalWrite(PIN_I2C_SDA, LOW); }
static void i2cSclHigh() { pinMode(PIN_I2C_SCL, INPUT_PULLUP); }
static void i2cSclLow()  { pinMode(PIN_I2C_SCL, OUTPUT); digitalWrite(PIN_I2C_SCL, LOW); }

static void i2cInit() { i2cSdaHigh(); i2cSclHigh(); delayMicroseconds(20); }
static void i2cStart() { i2cSdaHigh(); i2cSclHigh(); i2cDelay(); i2cSdaLow(); i2cDelay(); i2cSclLow(); i2cDelay(); }
static void i2cStop()  { i2cSdaLow();  i2cDelay(); i2cSclHigh(); i2cDelay(); i2cSdaHigh(); i2cDelay(); }

static bool i2cWriteByte(uint8_t b) {
    for (int i = 0; i < 8; i++) {
        if (b & 0x80) i2cSdaHigh(); else i2cSdaLow();
        i2cDelay(); i2cSclHigh(); i2cDelay(); i2cSclLow(); i2cDelay();
        b <<= 1;
    }
    i2cSdaHigh(); i2cDelay(); i2cSclHigh(); i2cDelay();
    bool ack = (digitalRead(PIN_I2C_SDA) == LOW);
    i2cSclLow(); i2cDelay();
    return ack;
}

static uint8_t i2cReadByte(bool sendAck) {
    uint8_t b = 0;
    i2cSdaHigh();
    for (int i = 0; i < 8; i++) {
        b <<= 1;
        i2cSclHigh(); i2cDelay();
        if (digitalRead(PIN_I2C_SDA) == HIGH) b |= 1;
        i2cSclLow(); i2cDelay();
    }
    if (sendAck) i2cSdaLow(); else i2cSdaHigh();
    i2cDelay(); i2cSclHigh(); i2cDelay(); i2cSclLow(); i2cDelay();
    i2cSdaHigh();
    return b;
}

static uint8_t crc8Sht(uint8_t b0, uint8_t b1) {
    uint8_t crc = 0xFF;
    uint8_t arr[2] = {b0, b1};
    for (int i = 0; i < 2; i++) {
        crc ^= arr[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc & 0x80) ? ((crc << 1) ^ 0x31) : (crc << 1);
        }
    }
    return crc;
}

static bool readGxht40(int& outTemp10, int& outHum) {
    i2cInit();
    i2cStart();
    if (!i2cWriteByte((GXHT40_ADDR << 1) | 0)) { i2cStop(); return false; }
    if (!i2cWriteByte(0xFD))                   { i2cStop(); return false; }
    i2cStop();

    delay(12);

    i2cStart();
    if (!i2cWriteByte((GXHT40_ADDR << 1) | 1)) { i2cStop(); return false; }
    uint8_t d[6];
    for (int i = 0; i < 6; i++) d[i] = i2cReadByte(i < 5);
    i2cStop();

    if (crc8Sht(d[0], d[1]) != d[2]) return false;
    if (crc8Sht(d[3], d[4]) != d[5]) return false;

    uint16_t rawT = ((uint16_t)d[0] << 8) | d[1];
    uint16_t rawH = ((uint16_t)d[3] << 8) | d[4];

    float tempC = -45.0f + 175.0f * (float)rawT / 65535.0f;
    float humP  = -6.0f  + 125.0f * (float)rawH / 65535.0f;
    if (humP < 0.0f) humP = 0.0f;
    if (humP > 100.0f) humP = 100.0f;

    outTemp10 = (int)(tempC * 10.0f + (tempC >= 0 ? 0.5f : -0.5f));
    outHum    = (int)(humP + 0.5f);
    return true;
}

// ==================== DeepSleep BK7238 ====================
static void goDeepSleep(uint32_t ms) {
    ledSet(false);
    WiFi.disconnect(true);
    delay(20);
    if (PIN_BTN != 255) {
        lt_deep_sleep_config_gpio(1UL << PIN_BTN, false); // wybudzenie stanem LOW (przycisk)
    }
    lt_deep_sleep_config_timer(ms);
    lt_deep_sleep_enter();
    while (true) { delay(1000); }
}

// ==================== MQTT F&Home ====================
static void mqttCallback(char* topic, byte* payload, unsigned int length) {
    String msg;
    for (unsigned int i = 0; i < length; i++) msg += (char)payload[i];
    msg.trim();
    if (String(topic) == SERVICE_TOPIC) {
        serviceMode = (msg == "1" || msg == "ON" || msg == "true");
    }
}

static void publishFhomeDiscovery() {
    String devKey = getCleanDevKey();
    String devUid = getDevUid();
    String dev = String("\"device\":{\"identifiers\":[\"fhome_var_") + devKey +
                 "\"],\"name\":\"" + String(cfg.dev_name) +
                 "\",\"manufacturer\":\"F&F Filipowski Sp. k.\",\"model\":\"mh-developer\"}";

    auto pubCfg = [&](const char* prop, const char* label, const char* unit, const char* dclass) {
        String eid = devUid + "_" + prop;
        String topic = "homeassistant/sensor/" + eid + "/config";
        String pl = "{\"name\":\"" + String(label) + "\",\"unique_id\":\"" + eid +
                    "\",\"state_topic\":\"homeassistant/sensor/" + eid + "/state\"";
        if (unit[0] != '\0')   pl += ",\"unit_of_measurement\":\"" + String(unit) + "\"";
        if (dclass[0] != '\0') pl += ",\"device_class\":\"" + String(dclass) + "\"";
        pl += "," + dev + "}";
        mqtt.publish(topic.c_str(), pl.c_str(), true);
    };

    pubCfg("temperatura", "1. Temperatura", "°C", "temperature");
    pubCfg("wilgotnosc",  "2. Wilgotnosc",  "%",  "humidity");
    pubCfg("ip",          "3. Adres IP",    "",   "");
}

static void publishFhomeState(int temp10, int hum) {
    char tbuf[16], hbuf[8], ipbuf[20];
    snprintf(tbuf, sizeof(tbuf), "%d.%d", temp10 / 10, abs(temp10 % 10));
    snprintf(hbuf, sizeof(hbuf), "%d", hum);
    IPAddress ip = WiFi.localIP();
    snprintf(ipbuf, sizeof(ipbuf), "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);

    String base = "homeassistant/sensor/" + getDevUid() + "_";
    mqtt.publish((base + "temperatura/state").c_str(), tbuf, true);
    mqtt.publish((base + "wilgotnosc/state").c_str(),  hbuf, true);
    mqtt.publish((base + "ip/state").c_str(), ipbuf, true);
}

// ==================== Panel WWW + Konfiguracja Wi-Fi/MQTT + OTA ====================
static void startWebServer() {
    server.on("/", HTTP_GET, []() {
        char tbuf[16], ipStr[20], gwStr[20], snStr[20];
        snprintf(tbuf, sizeof(tbuf), "%d.%d", g_temp10 / 10, abs(g_temp10 % 10));
        if (cfg.use_static_ip) {
            snprintf(ipStr, sizeof(ipStr), "%u.%u.%u.%u", cfg.ip[0], cfg.ip[1], cfg.ip[2], cfg.ip[3]);
        } else {
            ipStr[0] = '\0';
        }
        snprintf(gwStr, sizeof(gwStr), "%u.%u.%u.%u", cfg.gw[0], cfg.gw[1], cfg.gw[2], cfg.gw[3]);
        snprintf(snStr, sizeof(snStr), "%u.%u.%u.%u", cfg.sn[0], cfg.sn[1], cfg.sn[2], cfg.sn[3]);

        String html = "<!DOCTYPE html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'><title>" + String(cfg.dev_name) + " Konfiguracja</title>"
                      "<style>body{font-family:Arial;background:#181a1f;color:#eee;max-width:440px;margin:20px auto;padding:16px}"
                      "input{width:100%;padding:8px;margin:4px 0 12px;box-sizing:border-box;border-radius:4px;border:1px solid #444;background:#262930;color:#fff}"
                      "button,input[type=submit]{width:100%;padding:10px;background:#2196F3;color:#fff;border:0;border-radius:5px;font-size:15px;cursor:pointer}"
                      ".card{background:#22252b;padding:14px;border-radius:8px;margin-bottom:14px}</style></head><body>"
                      "<h2>" + String(cfg.dev_name) + " (BK7238)</h2>"
                      "<div class='card'><b>Temperatura:</b> " + String(tbuf) + " &deg;C &nbsp;|&nbsp; <b>Wilgotność:</b> " + String(g_hum) + " %</div>"
                      "<div class='card'><h3>Konfiguracja Wi-Fi, IP i MQTT</h3><form method='POST' action='/save'>"
                      "Wi-Fi SSID:<input name='ssid' value='" + String(cfg.wifi_ssid) + "'>"
                      "Wi-Fi Hasło:<input type='password' name='wpass' value='" + String(cfg.wifi_pass) + "'>"
                      "Statyczne IP (puste = DHCP):<input name='sip' placeholder='np. 192.168.1.150' value='" + String(ipStr) + "'>"
                      "Brama (Gateway):<input name='sgw' value='" + String(gwStr) + "'>"
                      "Maska podsieci:<input name='ssn' value='" + String(snStr) + "'>"
                      "MQTT Host:<input name='mhost' value='" + String(cfg.mqtt_host) + "'>"
                      "MQTT Port:<input type='number' name='mport' value='" + String(cfg.mqtt_port) + "'>"
                      "MQTT User:<input name='muser' value='" + String(cfg.mqtt_user) + "'>"
                      "MQTT Hasło:<input type='password' name='mpass' value='" + String(cfg.mqtt_pass) + "'>"
                      "Nazwa w F&amp;Home:<input name='dname' value='" + String(cfg.dev_name) + "'>"
                      "Interwał sprawdzania (sek):<input type='number' name='ssec' value='" + String(cfg.sleep_sec) + "'>"
                      "Próg ΔTemp (×0.1°C, 10=1.0°C):<input type='number' name='dt' value='" + String(cfg.delta_temp_x10) + "'>"
                      "Próg ΔWilg (%):<input type='number' name='dh' value='" + String(cfg.delta_hum) + "'>"
                      "<input type='submit' value='Zapisz i zrestartuj'></form></div>"
                      "<div class='card'><h3>Aktualizacja OTA (.uf2)</h3>"
                      "<form method='POST' action='/update' enctype='multipart/form-data'>"
                      "<input type='file' name='update'><input type='submit' value='Wgraj OTA'></form></div>"
                      "</body></html>";
        server.send(200, "text/html", html);
    });

    server.on("/save", HTTP_POST, []() {
        if (server.hasArg("ssid"))  strncpy(cfg.wifi_ssid, server.arg("ssid").c_str(), sizeof(cfg.wifi_ssid) - 1);
        if (server.hasArg("wpass")) strncpy(cfg.wifi_pass, server.arg("wpass").c_str(), sizeof(cfg.wifi_pass) - 1);
        if (server.hasArg("sip")) {
            String sip = server.arg("sip");
            sip.trim();
            IPAddress parsed;
            if (sip.length() > 0 && parsed.fromString(sip)) {
                cfg.use_static_ip = 1;
                for (int i = 0; i < 4; i++) cfg.ip[i] = parsed[i];
            } else {
                cfg.use_static_ip = 0;
            }
        }
        if (server.hasArg("sgw")) {
            IPAddress parsed;
            if (parsed.fromString(server.arg("sgw"))) {
                for (int i = 0; i < 4; i++) cfg.gw[i] = parsed[i];
            }
        }
        if (server.hasArg("ssn")) {
            IPAddress parsed;
            if (parsed.fromString(server.arg("ssn"))) {
                for (int i = 0; i < 4; i++) cfg.sn[i] = parsed[i];
            }
        }
        if (server.hasArg("mhost")) strncpy(cfg.mqtt_host, server.arg("mhost").c_str(), sizeof(cfg.mqtt_host) - 1);
        if (server.hasArg("mport")) cfg.mqtt_port = server.arg("mport").toInt();
        if (server.hasArg("muser")) strncpy(cfg.mqtt_user, server.arg("muser").c_str(), sizeof(cfg.mqtt_user) - 1);
        if (server.hasArg("mpass")) strncpy(cfg.mqtt_pass, server.arg("mpass").c_str(), sizeof(cfg.mqtt_pass) - 1);
        if (server.hasArg("dname")) strncpy(cfg.dev_name,  server.arg("dname").c_str(), sizeof(cfg.dev_name) - 1);
        if (server.hasArg("ssec"))  cfg.sleep_sec = max(10, (int)server.arg("ssec").toInt());
        if (server.hasArg("dt"))    cfg.delta_temp_x10 = max(1, (int)server.arg("dt").toInt());
        if (server.hasArg("dh"))    cfg.delta_hum = max(1, (int)server.arg("dh").toInt());
        saveConfig();
        // Wyczysc zapisany stan, zeby po restarcie wyslal nowe Discovery + pomiar
        lt_flash_erase_block(STATE_FLASH_ADDR);
        server.send(200, "text/html", "<h3>Zapisano! Restart czujnika...</h3>");
        delay(600);
        LT.restart();
    });

    // Diagnostyka LED: /led?p=26&v=0 (lub v=1)
    server.on("/led", HTTP_GET, []() {
        int p = server.arg("p").toInt();
        int v = server.arg("v").toInt();
        pinMode(p, OUTPUT);
        digitalWrite(p, v ? HIGH : LOW);
        server.send(200, "text/plain", "P" + String(p) + "=" + String(v));
    });

    // Diagnostyka GPIO do wykrycia pinu przycisku
    server.on("/pins", HTTP_GET, []() {
        static const uint8_t cand[] = {0, 1, 6, 7, 8, 9, 14, 15, 16, 20, 22, 23, 26, 28};
        String out = "{";
        for (size_t i = 0; i < sizeof(cand); i++) {
            pinMode(cand[i], INPUT_PULLUP);
            delayMicroseconds(20);
            int v = digitalRead(cand[i]);
            if (i > 0) out += ",";
            out += "\"P" + String(cand[i]) + "\":" + String(v);
        }
        out += "}";
        server.send(200, "application/json", out);
    });

    server.on("/update", HTTP_POST,
        []() {
            bool ok = !Update.hasError();
            server.send(200, "text/plain", ok ? "OK! Restart..." : "OTA FAIL");
            if (ok) { delay(500); LT.restart(); }
        },
        []() {
            HTTPUpload& upload = server.upload();
            if (upload.status == UPLOAD_FILE_START) {
                Update.begin(UPDATE_SIZE_UNKNOWN);
            } else if (upload.status == UPLOAD_FILE_WRITE) {
                Update.write(upload.buf, upload.currentSize);
            } else if (upload.status == UPLOAD_FILE_END) {
                Update.end(true);
            }
        }
    );
    server.begin();
}

static void enterApConfigMode() {
    apConfigMode = true;
    ledBlink(3, 100, 100); // 3 szybkie blyski = wejscie w tryb AP konfiguracji
    WiFi.mode(WIFI_AP);
    String apName = String(cfg.dev_name) + "_Config";
    apName.replace(" ", "_");
    WiFi.softAP(apName.c_str());
    startWebServer();
}

// ==================== Main Setup & Loop ====================
void setup() {
    ledSet(false);
    loadConfig();

    // Sprawdz czy przycisk wybudzil uklad z DeepSleep (nawet krotki klik!) albo jest trzymany 3 s -> AP!
    bool forceSend = (LT.getResetReason() == REBOOT_REASON_SLEEP_GPIO);
    if (PIN_BTN != 255) {
        pinMode(PIN_BTN, INPUT_PULLUP);
        if (digitalRead(PIN_BTN) == LOW) {
            forceSend = true;
            uint32_t t0 = millis();
            while (digitalRead(PIN_BTN) == LOW && (millis() - t0) < 3000) {
                // Szybkie mruganie LED podczas odliczania 3 s do trybu AP
                ledSet(((millis() - t0) / 150) % 2 == 0);
                delay(20);
            }
            ledSet(false);
            if ((millis() - t0) >= 3000) {
                readGxht40(g_temp10, g_hum);
                enterApConfigMode();
                return;
            }
        }
    }

    // 1. Odczyt GXHT40 BEZ wlaczania Wi-Fi (~20 ms @ 15 mA!)
    bool ok = readGxht40(g_temp10, g_hum);
    if (!ok) { delay(20); ok = readGxht40(g_temp10, g_hum); }

    // 2. Odczyt ostatnio wyslanych wartosci z Flash
    int lastTemp10 = -9999, lastHum = -9999;
    bool firstBoot = !loadSavedState(lastTemp10, lastHum);

    bool changed = firstBoot || forceSend
                || (ok && abs(g_temp10 - lastTemp10) >= (int)cfg.delta_temp_x10)
                || (ok && abs(g_hum - lastHum) >= (int)cfg.delta_hum);

    if (!changed) {
        goDeepSleep((uint32_t)cfg.sleep_sec * 1000UL);
    }

    // 3. Zmiana wykryta -> wlacz Wi-Fi i wyslij po MQTT
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    if (cfg.use_static_ip) {
        WiFi.config(IPAddress(cfg.ip[0], cfg.ip[1], cfg.ip[2], cfg.ip[3]),
                    IPAddress(cfg.gw[0], cfg.gw[1], cfg.gw[2], cfg.gw[3]),
                    IPAddress(cfg.sn[0], cfg.sn[1], cfg.sn[2], cfg.sn[3]),
                    IPAddress(cfg.gw[0], cfg.gw[1], cfg.gw[2], cfg.gw[3]));
    }
    WiFi.begin(cfg.wifi_ssid, cfg.wifi_pass);

    uint32_t t0 = millis();
    while (WiFi.status() != WL_CONNECTED && (millis() - t0) < 20000) {
        delay(50);
    }

    if (WiFi.status() == WL_CONNECTED) {
        mqtt.setBufferSize(1024);
        mqtt.setServer(cfg.mqtt_host, cfg.mqtt_port);
        mqtt.setCallback(mqttCallback);

        String clientId = String("TH01-") + getCleanDevKey();
        if (mqtt.connect(clientId.c_str(), cfg.mqtt_user, cfg.mqtt_pass)) {
            mqtt.subscribe(SERVICE_TOPIC);
            if (firstBoot || forceSend) publishFhomeDiscovery();
            if (ok) {
                publishFhomeState(g_temp10, g_hum);
                ledBlink(1, 80, 0); // 1 krotkie mrugniecie = wyslano pomiar po MQTT
            }

            uint32_t m0 = millis();
            while (millis() - m0 < 400) { mqtt.loop(); delay(10); }

            if (ok) saveStateToFlash(g_temp10, g_hum);

            if (serviceMode) {
                publishFhomeDiscovery();
                startWebServer();
                lastServiceReadMs = millis();
                return;
            }

            mqtt.disconnect();
            delay(50);
        }
    }

    goDeepSleep((uint32_t)cfg.sleep_sec * 1000UL);
}

void loop() {
    server.handleClient();
    if (apConfigMode) {
        // Wolne mruganie co 800 ms w trybie konfiguracji AP (192.168.43.1)
        if (millis() - lastLedBlinkMs >= 800) {
            lastLedBlinkMs = millis();
            ledSet(!ledState);
        }
        delay(10);
        return;
    }
    if (mqtt.connected()) mqtt.loop();
    if (!serviceMode) goDeepSleep((uint32_t)cfg.sleep_sec * 1000UL);
    if (millis() - lastServiceReadMs > 15000) {
        lastServiceReadMs = millis();
        if (readGxht40(g_temp10, g_hum) && mqtt.connected()) {
            publishFhomeState(g_temp10, g_hum);
        }
    }
    delay(10);
}
