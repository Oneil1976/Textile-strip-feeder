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
<img width="997" height="663" alt="image" src="https://github.com/user-attachments/assets/b7c451dd-8f9e-4076-ad30-e2cf97c53e0f" />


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
Kontrolér Ruida RDC8445S má priamo na základnej doske oddelené 6-pinové svorkovnice pre výstupy (CN1) a vstupy (CN2). Nepotrebujete k nemu žiadny špeciálny prevodník od Ruidy – stačia štandardné 24V väzbové relé na DIN lištu pre galvanické oddelenie medzi zdrojom lasera a PLC.   
ManualsLib
+ 1

Tu je presné rozloženie pinov a zapojenie priamo pre RDC8445S:   
ManualsLib

1. Konektor CN1 – Výstupy z RDC8445S 
→
→ Vstupy do PLC   
ManualsLib
Výstupy sú typu Open Collector (spínajú GND) a zvládnu spínať 24V relé (max. 500 mA na kanál).   
Manuals.plus

Pin	Označenie	Funkcia na RDC8445S	Využitie pre PLC
1	GND	Zem 24V zdroja	Spoločná zem
2	Out2	Univerzálny výstup (rezerva / koniec práce)	Voliteľný stavový signál
3	Out1	Univerzálny výstup (často sa viaže na koniec cyklu / polohu)	Voliteľný stavový signál
4	Status	Stav behu stroja (Running)	Kľúčový signál pre PLC ("Laser Busy") – aktívny počas rezania/gravírovania
5	Wind	Ovládanie ofuku (Air Assist)	Spínanie elektromagnetického ventilu vzduchu / odsávania
6	+24V	Napájanie +24V z kontroléra	Napájanie cievok väzbových relé
Zapojenie cievky relé (napr. signál Status):

Plus pól cievky relé (A1) pripojte na CN1 Pin 6 (+24V).

Mínus pól cievky relé (A2) pripojte na CN1 Pin 4 (Status).

Cez spínací kontakt (NO) tohto relé priveďte 24V z PLC zdroja na digitálny vstup PLC (napr. I0.0). Kým je vstup v 1, laser pracuje. Akonáhle spadne do 0, PLC vie, že cyklus skončil.

2. Konektor CN2 – Výstupy z PLC 
→
→ Vstupy do RDC8445S
Vstupy sú opticky oddelené a aktivujú sa spojením s GND (aktívna úroveň LOW).   
Manuals+

Pin	Označenie	Funkcia na RDC8445S	Využitie pre PLC
1	GND	Zem 24V zdroja	Spoločný potenciál pre spínanie vstupov
2	FootSW	Nožný spínač (Start / Pause)	Štart cyklu z PLC (impulz)
3	DrProc	Ochrana dverí (Door Protect)	Bezpečnostný interlock / Stop z PLC
4	Shot	Hardvérový testovací impulz lúča (Pulse)	Pre PLC nepoužívať (páli na mieste)
5	IN1	Univerzálny vstup (rezerva)	Rezerva
6	+24V	Napájanie +24V z kontroléra	Napájanie
Zapojenie kontaktov relé (ovládaných z výstupov PLC):

Relé K1 (Štart cyklu): Spínací kontakt (NO) zapojte medzi CN2 Pin 1 (GND) a CN2 Pin 2 (FootSW). PLC pošle impulz v dĺžke cca 150 – 200 ms.   
Manuals+

Relé K2 (Bezpečnosť / Povolenie chodu): Spínací kontakt (NO) zapojte medzi CN2 Pin 1 (GND) a CN2 Pin 3 (DrProc). Kontakt musí byť zopnutý po celú dobu chodu; jeho rozopnutím PLC okamžite pozastaví prácu a zablokuje laser.   
Manuals+
+ 1

3. Dôležité nastavenia priamo v RDC8445S (RDWorks / HMI panel)   
Fablab Coh@bit
Aby tieto vstupy fungovali pre automatizáciu spoľahlivo, je potrebné v Vendor Settings (heslo pre RDC8445S je štandardne RD8888) skontrolovať:

Enable Door Protect: Nastaviť na Yes (ak používate DrProc na zastavenie z PLC).

Foot Switch Mode: Ponechať v režime Start/Pause (štandardne impulz spustí aktuálne zvolený súbor v pamäti).

Návrat do východiskovej polohy (Return Position): V User Parameters nastavte návrat hlavy po dokončení práce na Origin (počiatočný bod úlohy), aby po každom cykle laser odišiel do rovnakej pozície a bol pripravený na ďalší štartovací impulz z PLC.

4. Bonus pri RDC8445S: Ethernet / Wi-Fi / Web rozhranie   
ManualsLib
Na rozdiel od starších modelov (ako RDC6442) má RDC8445S vylepšený sieťový stack s podporou Ethernetu, Wi-Fi aj vstavaného WEB rozhrania.   
ManualsLib

Ak potrebujete z PLC iba spúšťať jeden predvolený program v pamäti (napr. značenie kusu po založení), vyššie uvedené hardvérové reléové prepojenie (CN1/CN2) je najrýchlejšie, najodolnejšie a priemyselne najčistejšie riešenie.

Ak by ste potrebovali dynamicky meniť súbory alebo posielať z PLC dáta (napr. DMC kódy, sériové čísla), dá sa to riešiť cez Ethernet (UDP protokol) cez nadriadené PC/Raspberry Pi, ktoré vygeneruje súbor a odošle ho do RDC8445S.
