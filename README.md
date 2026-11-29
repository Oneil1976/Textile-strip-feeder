# Textile-strip-feeder
Develop textile strip feeder, that push the textile strip in certain distance. Aim is to unwide textile strip from roll and stop it in exact position. Than CO2 laser beam will cut the stripe.
## Feasibility options  
Use:
- Construction box from old Label printer Zebra with stepper motor, gearbox and rubber roller GK420T
- ESP8266 board Wemos D1 R2 mini
- Stepper motor amplifier A4988
- Configuration do by WebInterface of ESP
- Interface with ruida conntroller by two signals BUSY and PUSH over relay to isolate both controlls
- Power source 24VDC for motor and secondary DC/DC step-down to 5VDC for ESP
----------------------
<img width="699" height="697" alt="image" src="https://github.com/user-attachments/assets/dc53a88b-dd7d-4b27-8a60-a3a1dede3b2b" />
<img width="756" height="756" alt="image" src="https://github.com/user-attachments/assets/a3d08f2c-f381-42d6-abfc-b402196f235d" />

<img width="611" height="402" alt="image" src="https://github.com/user-attachments/assets/cc119de0-ce97-48e9-9b70-61e5c97a988f" />

<img width="388" height="401" alt="image" src="https://github.com/user-attachments/assets/9bfe678b-99bd-4797-8b12-e2732393ce31" />
<img width="584" height="1075" alt="image" src="https://github.com/user-attachments/assets/8a10a2b8-8e77-42c4-a450-3ed0100c0372" />

## Realisation
/*
 * Ovládanie krokového motora (ENABLE / DIRECTION / PULSE) cez web GUI
 * Doska: WeMos D1 mini (ESP8266), Arduino SDK (ESP8266 core)
 *
 * WiFi AP:  SSID "StepperCTRL"  heslo "12345678"
 * GUI:      http://192.168.4.1/          -> Main    (dráha v mm, ENABLE, START, STOP, CW/CCW, kalibrácia)
 *           http://192.168.4.1/setting   -> Setting (manuálne kroky/rýchlosť, zapojenie)
 *
 * Zapojenie (3.3 V logika!):
 *   D1 (GPIO5)  -> ENABLE     (výstup)
 *   D2 (GPIO4)  -> DIRECTION  (výstup)
 *   D5 (GPIO14) -> PULSE      (výstup)
 *   D6 (GPIO12) <- START      (vstup, aktívny v log.0 = spojiť na GND, interný pull-up)
 *   D7 (GPIO13) -> BUSY       (výstup, log.1 počas chodu motora, log.0 po ukončení)
 *   GND         -> spoločná zem s driverom
 *
 * Pulzy generuje hardvérový Timer1 (ISR) -> presná frekvencia
 * nezávislá od WiFi a webservera.
 * Akcelerácia a decelerácia: lineárna rampa v Hz/s (nastavuje sa v Setting),
 * štart rampy od RAMP_START_FREQ. Pri krátkej dráhe vznikne trojuholníkový profil.
 * Kalibrácia, predvolená dráha, rýchlosť a rampy sa ukladajú do EEPROM
 * (zápis sa robí až keď motor stojí).
 */
