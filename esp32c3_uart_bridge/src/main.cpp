#include <Arduino.h>

// ESP32-C3 SuperMini USB-UART Bridge dla flashowania Beken BK7238 (T1-CHL)
// Stala predkosc 115200 bps + duze bufory 16 KB (bez ryzyka utkniecia na innej predkosci).

static constexpr int UART_RX_PIN = 20;      // Pad RX na ESP32-C3 SuperMini
static constexpr int UART_TX_PIN = 21;      // Pad TX na ESP32-C3 SuperMini
static constexpr int LED_PIN = 8;           // Wbudowana dioda LED (active LOW)
static constexpr int BOOT_BTN_PIN = 9;      // Przycisk BOOT na ESP32-C3 SuperMini
static constexpr int TARGET_CEN_PIN = 4;    // Opcjonalny reset CEN (open-drain)

static constexpr uint32_t UART_BAUD = 115200;
static constexpr size_t BUF_SIZE = 512;

static uint8_t bufUsbToUart[BUF_SIZE];
static uint8_t bufUartToUsb[BUF_SIZE];
static uint32_t lastActivityMs = 0;
static bool lastBtnState = HIGH;

void setup() {
    pinMode(LED_PIN, OUTPUT);
    digitalWrite(LED_PIN, HIGH);

    pinMode(BOOT_BTN_PIN, INPUT_PULLUP);
    pinMode(TARGET_CEN_PIN, INPUT);

    Serial.setRxBufferSize(16384);
    Serial.setTxBufferSize(8192);
    Serial.begin(UART_BAUD);

    Serial1.setRxBufferSize(16384);
    Serial1.setTxBufferSize(16384);
    Serial1.begin(UART_BAUD, SERIAL_8N1, UART_RX_PIN, UART_TX_PIN);
}

void loop() {
    bool activity = false;

    int availUsb = Serial.available();
    if (availUsb > 0) {
        size_t toRead = static_cast<size_t>(availUsb);
        if (toRead > BUF_SIZE) toRead = BUF_SIZE;
        size_t n = Serial.readBytes(bufUsbToUart, toRead);
        if (n > 0) {
            Serial1.write(bufUsbToUart, n);
            activity = true;
        }
    }

    int availUart = Serial1.available();
    if (availUart > 0) {
        size_t toRead = static_cast<size_t>(availUart);
        if (toRead > BUF_SIZE) toRead = BUF_SIZE;
        size_t n = Serial1.readBytes(bufUartToUsb, toRead);
        if (n > 0) {
            Serial.write(bufUartToUsb, n);
            activity = true;
        }
    }

    if (activity) {
        lastActivityMs = millis();
        digitalWrite(LED_PIN, LOW);
    } else if (millis() - lastActivityMs > 30) {
        digitalWrite(LED_PIN, HIGH);
    }

    bool btnState = digitalRead(BOOT_BTN_PIN);
    if (lastBtnState == HIGH && btnState == LOW) {
        pinMode(TARGET_CEN_PIN, OUTPUT);
        digitalWrite(TARGET_CEN_PIN, LOW);
        delay(150);
        pinMode(TARGET_CEN_PIN, INPUT);
    }
    lastBtnState = btnState;
}
