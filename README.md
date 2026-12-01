# Tuya Temp na MQTT (Barex / TH01)

Projekt zastąpienia fabrycznego oprogramowania Tuya w bateryjnym czujniku temperatury i wilgotności Wi-Fi (**Barex / klon TH01**, 2x AAA) lokalnym firmware'em (OpenBeken / ESPHome / PlatformIO) komunikującym się wyłącznie po **MQTT** bez chmury Tuya.

## Dane urządzenia
- **Model:** Barex / Tuya TH01 (Wi-Fi, zasilanie 2x AAA)
- **MAC:** `ac:f8:78:0d:95:8f` (OUI: Tuya Smart Inc.)
- **IP (LAN):** `192.168.1.187`

## Status
- [x] Rozpoznanie w sieci LAN i weryfikacja OUI MAC
- [x] Ocena możliwości OTA (`tuya-cloudcutter`) — rekomendowany flash przez USB-UART 3.3V
- [ ] Identyfikacja modułu Wi-Fi / czujnika / TuyaMCU na PCB
- [ ] Backup fabrycznego flasha 2 MB i wgranie docelowego firmware'u
- [ ] Konfiguracja MQTT + DeepSleep (oszczędzanie baterii 2x AAA)
