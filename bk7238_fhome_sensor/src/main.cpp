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
static constexpr uint32_t STATE_FLASH_ADDR = 0x1E8000; // wolny sektor (RF = 0x1E3000)

struct SavedState {
    uint32_t magic;
    int32_t  temp10;
    int32_t  hum;
    uint32_t checksum;
};
static constexpr uint32_t STATE_MAGIC = 0x54483031; // "TH01"

// === Progi wysylki i interwal sprawdzania (bez Wi-Fi!) ===
static constexpr uint32_t SLEEP_DURATION_MS = 300000; // 5 minut (300 s)
static constexpr int DELTA_TEMP_X10 = 10;             // 1.0 C (w dziesiatych stopnia)
static constexpr int DELTA_HUM = 3;                   // 3 % RH

// === Stale IP dla blyskawicznego polaczenia Wi-Fi (< 1.5 s bez DHCP) ===
static const IPAddress STATIC_IP(192, 168, 1, 149);
static const IPAddress GATEWAY(192, 168, 1, 1);
static const IPAddress SUBNET(255, 255, 255, 0);
static const IPAddress DNS_IP(192, 168, 1, 1);

// === Identyfikatory F&Home (zgodne z projektem czujnik obecnosci) ===
static const char* DEV_KEY = "barex_th01_c8478c428848";
static const char* DEV_UID = "fhome_barex_th01_c8478c428848";
static const char* SERVICE_TOPIC = "fhome/barex_th01/service";

static WiFiClient wifiClient;
static PubSubClient mqtt(wifiClient);
static WebServer server(80);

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

static bool serviceMode = false;
static int g_temp10 = 0;
static int g_hum = 0;
static uint32_t lastServiceReadMs = 0;

// ==================== Software I2C dla GXHT40 ====================
static inline void i2cDelay() { delayMicroseconds(5); }

static void i2cSdaHigh() { pinMode(PIN_I2C_SDA, INPUT_PULLUP); }
static void i2cSdaLow()  { pinMode(PIN_I2C_SDA, OUTPUT); digitalWrite(PIN_I2C_SDA, LOW); }
static void i2cSclHigh() { pinMode(PIN_I2C_SCL, INPUT_PULLUP); }
static void i2cSclLow()  { pinMode(PIN_I2C_SCL, OUTPUT); digitalWrite(PIN_I2C_SCL, LOW); }

static void i2cInit() {
    i2cSdaHigh();
    i2cSclHigh();
    delayMicroseconds(20);
}

static void i2cStart() {
    i2cSdaHigh(); i2cSclHigh(); i2cDelay();
    i2cSdaLow();  i2cDelay();
    i2cSclLow();  i2cDelay();
}

static void i2cStop() {
    i2cSdaLow();  i2cDelay();
    i2cSclHigh(); i2cDelay();
    i2cSdaHigh(); i2cDelay();
}

static bool i2cWriteByte(uint8_t b) {
    for (int i = 0; i < 8; i++) {
        if (b & 0x80) i2cSdaHigh(); else i2cSdaLow();
        i2cDelay();
        i2cSclHigh(); i2cDelay();
        i2cSclLow();  i2cDelay();
        b <<= 1;
    }
    i2cSdaHigh(); i2cDelay();
    i2cSclHigh(); i2cDelay();
    bool ack = (digitalRead(PIN_I2C_SDA) == LOW);
    i2cSclLow();  i2cDelay();
    return ack;
}

static uint8_t i2cReadByte(bool sendAck) {
    uint8_t b = 0;
    i2cSdaHigh();
    for (int i = 0; i < 8; i++) {
        b <<= 1;
        i2cSclHigh(); i2cDelay();
        if (digitalRead(PIN_I2C_SDA) == HIGH) b |= 1;
        i2cSclLow();  i2cDelay();
    }
    if (sendAck) i2cSdaLow(); else i2cSdaHigh();
    i2cDelay();
    i2cSclHigh(); i2cDelay();
    i2cSclLow();  i2cDelay();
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

    delay(12); // czas konwersji high-precision GXHT40 (~7 ms)

    i2cStart();
    if (!i2cWriteByte((GXHT40_ADDR << 1) | 1)) { i2cStop(); return false; }
    uint8_t d[6];
    for (int i = 0; i < 6; i++) {
        d[i] = i2cReadByte(i < 5);
    }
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
    WiFi.disconnect(true);
    delay(20);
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
    String dev = String("\"device\":{\"identifiers\":[\"fhome_var_") + DEV_KEY +
                 "\"],\"name\":\"Barex TH01\",\"manufacturer\":\"F&F Filipowski Sp. k.\",\"model\":\"mh-developer\"}";

    auto pubCfg = [&](const char* prop, const char* label, const char* unit, const char* dclass) {
        String eid = String(DEV_UID) + "_" + prop;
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
    char tbuf[16];
    int whole = temp10 / 10;
    int frac = abs(temp10 % 10);
    snprintf(tbuf, sizeof(tbuf), "%d.%d", whole, frac);

    char hbuf[8];
    snprintf(hbuf, sizeof(hbuf), "%d", hum);

    char ipbuf[20];
    IPAddress ip = WiFi.localIP();
    snprintf(ipbuf, sizeof(ipbuf), "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);

    String base = String("homeassistant/sensor/") + DEV_UID + "_";
    mqtt.publish((base + "temperatura/state").c_str(), tbuf, true);
    mqtt.publish((base + "wilgotnosc/state").c_str(),  hbuf, true);
    mqtt.publish((base + "ip/state").c_str(), ipbuf, true);
}

// ==================== Tryb serwisowy WWW + OTA ====================
static void startServiceWebServer() {
    server.on("/", HTTP_GET, []() {
        char tbuf[16];
        snprintf(tbuf, sizeof(tbuf), "%d.%d", g_temp10 / 10, abs(g_temp10 % 10));
        String html = "<!DOCTYPE html><html><head><meta charset='utf-8'><title>Barex TH01 Serwis</title></head>"
                      "<body style='font-family:Arial;background:#1a1a1a;color:#eee;text-align:center;padding:30px;'>"
                      "<h2>Barex TH01 (BK7238 Ultra-Battery)</h2>"
                      "<p><b>Temperatura:</b> " + String(tbuf) + " &deg;C</p>"
                      "<p><b>Wilgotność:</b> " + String(g_hum) + " %</p>"
                      "<p>Tryb serwisowy aktywny (<code>fhome/barex_th01/service = 1</code>).</p>"
                      "<p>Wyślij <code>0</code> na ten temat MQTT, aby wrócić do DeepSleep.</p>"
                      "<hr><h3>Aktualizacja OTA (.rbl / .bin)</h3>"
                      "<form method='POST' action='/update' enctype='multipart/form-data'>"
                      "<input type='file' name='update'><br><br>"
                      "<input type='submit' value='Wgraj OTA'></form>"
                      "</body></html>";
        server.send(200, "text/html", html);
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

// ==================== Main Setup & Loop ====================
void setup() {
    // 1. NAJPIERW odczyt GXHT40 BEZ wlaczania Wi-Fi (~20 ms @ 15 mA!)
    bool ok = readGxht40(g_temp10, g_hum);
    if (!ok) {
        // Jesli odczyt sie nie udal, sprobuj jeszcze raz po 20 ms
        delay(20);
        ok = readGxht40(g_temp10, g_hum);
    }

    // 2. Odczyt ostatnio wyslanych wartosci z Flash (0x1E8000)
    int lastTemp10 = -9999;
    int lastHum    = -9999;
    bool firstBoot = !loadSavedState(lastTemp10, lastHum);
    bool changed = firstBoot
                || (ok && abs(g_temp10 - lastTemp10) >= DELTA_TEMP_X10)
                || (ok && abs(g_hum - lastHum) >= DELTA_HUM);

    // Jesli brak zmiany (< 1.0 C i < 3% RH), NATYCHMIAST spimy BEZ wlaczania Wi-Fi!
    if (!changed) {
        goDeepSleep(SLEEP_DURATION_MS);
    }

    // 3. Zmiana wykryta -> wlacz Wi-Fi ze stalym IP i wyslij po MQTT
    WiFi.mode(WIFI_STA);
    WiFi.config(STATIC_IP, GATEWAY, SUBNET, DNS_IP);
    WiFi.begin(WIFI_SSID, WIFI_PASS);

    uint32_t t0 = millis();
    while (WiFi.status() != WL_CONNECTED && (millis() - t0) < 8000) {
        delay(50);
    }

    if (WiFi.status() == WL_CONNECTED) {
        mqtt.setBufferSize(1024);
        mqtt.setServer(MQTT_HOST, MQTT_PORT);
        mqtt.setCallback(mqttCallback);

        String clientId = String("TH01-") + DEV_KEY;
        if (mqtt.connect(clientId.c_str(), MQTT_USER, MQTT_PASS)) {
            mqtt.subscribe(SERVICE_TOPIC);
            if (firstBoot) {
                publishFhomeDiscovery();
            }
            if (ok) {
                publishFhomeState(g_temp10, g_hum);
            }

            // Krotkie okno 400 ms na odbior ewentualnej flagi trybu serwisowego (retained)
            uint32_t m0 = millis();
            while (millis() - m0 < 400) {
                mqtt.loop();
                delay(10);
            }

            // Zapisz nowe wartosci do Flash dopiero po udanej wysylce MQTT
            if (ok) {
                saveStateToFlash(g_temp10, g_hum);
            }

            if (serviceMode) {
                publishFhomeDiscovery();
                startServiceWebServer();
                lastServiceReadMs = millis();
                return; // Zostajemy obudzeni w trybie serwisowym!
            }

            mqtt.disconnect();
            delay(50);
        }
    }

    // 4. Natychmiastowy powrot do DeepSleep na 5 minut
    goDeepSleep(SLEEP_DURATION_MS);
}

void loop() {
    // Wykonywane TYLKO w trybie serwisowym (fhome/barex_th01/service = 1)
    server.handleClient();
    if (mqtt.connected()) {
        mqtt.loop();
    }
    if (!serviceMode) {
        goDeepSleep(SLEEP_DURATION_MS);
    }
    if (millis() - lastServiceReadMs > 15000) {
        lastServiceReadMs = millis();
        if (readGxht40(g_temp10, g_hum) && mqtt.connected()) {
            publishFhomeState(g_temp10, g_hum);
        }
    }
    delay(10);
}
