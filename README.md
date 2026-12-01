# Tuya Temp na MQTT (Barex / TH01)

Projekt zastąpienia fabrycznego oprogramowania Tuya w bateryjnym czujniku temperatury i wilgotności Wi-Fi (**Barex / klon TH01**, 2x AAA) lokalnym firmware'em (OpenBeken / ESPHome / PlatformIO) komunikującym się wyłącznie po **MQTT** bez chmury Tuya.

## Dane urządzenia
- **Model:** Barex / Tuya TH01 (`SERSORS_TEMPHUM_TY_T01_V4`, zasilanie 2x AAA)
- **Moduł Wi-Fi:** `T1-CHL` (`AU5250XA`) — **Tuya T1-C-HL** (SoC **Beken BK7238**, 2 MB Flash Puya `P25Q16HBK`)
- **Czujnik temp./wilg.:** **`GXHT40`** (kompatybilny z SHT40, I2C `0x44`, **`SCL = P24`**, **`SDA = P17`**, brak TuyaMCU)
- **Przycisk na obudowie:** **`P22`** (active LOW) — wybudzanie z `DeepSleep`, krótkie kliknięcie = natychmiastowa wysyłka MQTT, przytrzymanie **3 s** = tryb AP **`<nazwa>_Config`** (`http://192.168.43.1`) do konfiguracji Wi-Fi/IP/MQTT i OTA
- **Dioda LED:** **`P21`** (active HIGH) — 1 krótkie mrugnięcie (80 ms) po wysyłce MQTT, szybkie mruganie podczas trzymania przycisku 3 s, 3 błyski przy wejściu w AP, wolne mruganie (co 800 ms) w trybie AP, wyłączona w `DeepSleep`
- **Firmware docelowy:** **Własny firmware Ultra-Battery (PlatformIO + LibreTiny `generic-bk7238`)**
- **IP (LAN, statyczne):** `192.168.1.149` (MAC: `c8:47:8c:42:88:48`)

## Struktura projektu
- `bk7238_fhome_sensor/` — docelowy firmware **Ultra-Battery** (PlatformIO + LibreTiny BK7238):
  - Co **5 min** budzi się **bez Wi-Fi** (~20 ms @ 15 mA), odczytuje `GXHT40` (CRC8) i porównuje z ostatnim stanem zapisanym we Flash (`0x1E8000`).
  - Jeśli `ΔT < 1.0°C` i `ΔRH < 3%` → natychmiast wraca w `DeepSleep` (bez włączania Wi-Fi!).
  - Jeśli `ΔT ≥ 1.0°C` lub `ΔRH ≥ 3%` → łączy się po stałym IP `192.168.1.149`, publikuje **F&Home MQTT Discovery + State** na `192.168.1.21:1883` i wraca w `DeepSleep`.
  - **Tryb serwisowy + OTA:** publikacja `1` (retained) na `fhome/barex_th01/service` uruchamia panel WWW + `/update` OTA pod `http://192.168.1.149/`; publikacja `0` wraca do `DeepSleep`.
- `esp32c3_uart_bridge/` — projekt PlatformIO zamieniający **ESP32-C3 SuperMini** w mostek USB-UART 3.3V (`115200 bps`, bufory 16 KB) do backupu i flashowania BK7238.
- `openbeken/` — alternatywna konfiguracja OpenBK7238 Berry (`gxht40.be` + `autoexec.bat`).

## Status
- [x] Rozpoznanie w sieci LAN i analiza 2 MB backupu flasha (`T1-CHL` / **Beken BK7238** + **`GXHT40`**, bez TuyaMCU)
- [x] Mostek USB-UART na ESP32-C3 SuperMini + wgranie bootloadera OpenBK7238 (`CRC32` OK)
- [x] Wykrycie pinów I2C (`SCL=P24`, `SDA=P17`, `0x44`) i weryfikacja z **F&Home (`192.168.1.21:1883`)**
- [x] Kompilacja i wgranie przez Wi-Fi OTA dedykowanego firmware'u **Ultra-Battery (LibreTiny BK7238)** — zweryfikowano live WWW + wszystkie 6 tematów F&Home MQTT
