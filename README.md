# Tuya Temp na MQTT (Barex / TH01)

Projekt zastąpienia fabrycznego oprogramowania Tuya w bateryjnym czujniku temperatury i wilgotności Wi-Fi (**Barex / klon TH01**, 2x AAA) lokalnym firmware'em (OpenBeken / ESPHome / PlatformIO) komunikującym się wyłącznie po **MQTT** bez chmury Tuya.

## Dane urządzenia
- **Model:** Barex / Tuya TH01 (`SERSORS_TEMPHUM_TY_T01_V4`, zasilanie 2x AAA)
- **Moduł Wi-Fi:** `T1-CHL` (`AU5250XA`) — **Tuya T1-C-HL** (SoC **Beken BK7238**, 2 MB Flash Puya `P25Q16HBK`)
- **Czujnik temp./wilg.:** **`GXHT40`** (kompatybilny z SHT40, I2C `0x44`, **`SCL = P24`**, **`SDA = P17`**, brak TuyaMCU)
- **Firmware:** **OpenBK7238 `v1.18.322_berry`** (lokalny MQTT + Berry `Wire` I2C)
- **IP (LAN):** `192.168.1.149` (MAC OpenBeken: `c8:47:8c:42:88:48`)

## Struktura projektu
- `esp32c3_uart_bridge/` — projekt PlatformIO zamieniający **ESP32-C3 SuperMini** w mostek USB-UART 3.3V (`115200 bps`, bufory 16 KB) do backupu i flashowania BK7238.
- `openbeken/gxht40.be` — sterownik Berry dla `GXHT40` (z weryfikacją CRC8) + publikacja **F&Home MQTT Discovery** (`homeassistant/sensor/fhome_barex_th01_c8478c428848_*`).
- `openbeken/autoexec.bat` — skrypt startowy OpenBK7238 (z przygotowanym blokiem `DeepSleep` + trybem serwisowym `CH15=1`).

## Status
- [x] Rozpoznanie w sieci LAN i analiza 2 MB backupu flasha (`T1-CHL` / **Beken BK7238** + **`GXHT40`**, bez TuyaMCU)
- [x] Mostek USB-UART na ESP32-C3 SuperMini + wgranie `OpenBK7238 v1.18.322_berry` (CRC32 zweryfikowane)
- [x] Automatyczne wykrycie pinów I2C (`SCL=P24`, `SDA=P17`, `0x44`) i sterownik Berry `gxht40.be`
- [x] Konfiguracja MQTT pod broker **F&Home (`192.168.1.21:1883`)** — zweryfikowano 6 tematów retained (`config` + `state`)
- [ ] Włączenie `DeepSleep` w `autoexec.bat` po potwierdzeniu widoczności czujnika w F&Home
