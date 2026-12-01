// Konfiguracja startowa OpenBK7238 dla Barex TH01 (T1-CHL + GXHT40 + F&Home MQTT)
// Uruchomienie sterownika GXHT40 (SCL=P24, SDA=P17, I2C 0x44) z 5 s opoznieniem przed MQTT Discovery
berry import gxht40

// === TRYB BATERYJNY 2x AAA (DeepSleep) ===
// Odkomentuj ponizsza linie, gdy potwierdzisz ze czujnik pojawil sie w F&Home:
// Czujnik po 15 s (po wyslaniu MQTT) usnie na 600 s (10 min).
// Tryb serwisowy: ustaw CH15=1 (np. przez web/MQTT), aby zablokowac usypianie.
// addRepeatingEvent 15 1 if $CH15==0 then DeepSleep 600
