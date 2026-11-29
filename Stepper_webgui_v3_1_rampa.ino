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

#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <EEPROM.h>

// ---------------- Konfigurácia ----------------
const char* AP_SSID = "StepperCTRL";
const char* AP_PASS = "12345678";      // min. 8 znakov, alebo "" pre otvorenú sieť

#define PIN_ENABLE    5     // D1
#define PIN_DIR       4     // D2
#define PIN_PULSE     14    // D5
#define PIN_START_IN  12    // D6  vstup START
#define PIN_BUSY_OUT  13    // D7  výstup BUSY (1 = motor beží)

// Polarita signálov - upraviť podľa drivera
#define ENABLE_ACTIVE_LEVEL  LOW    // úroveň, pri ktorej je driver zapnutý
#define DIR_CW_LEVEL         HIGH   // úroveň DIR pre smer CW
#define START_ACTIVE_LEVEL   LOW    // úroveň na vstupe START, ktorá spúšťa chod
#define START_DEBOUNCE_MS    30

#define FREQ_MIN     1UL            // Hz
#define FREQ_MAX     20000UL        // Hz (obmedzenie kvôli ISR)
#define TIMER_TICKS_PER_SEC 5000000UL   // Timer1: 80 MHz / 16
#define TIMER_HALF_TICKS    2500000.0f  // = TIMER_TICKS_PER_SEC / 2 (pre výpočet pol-periódy)

// Akcelerácia / decelerácia (lineárna rampa v Hz/s)
#define RAMP_START_FREQ     100.0f      // Hz - štartovacia a koncová frekvencia rampy
#define ACC_MAX             1000000.0f  // Hz/s - horná hranica pre nastavenie

// ---------------- Uložená konfigurácia (EEPROM) ----------------
struct Config {
  uint32_t magic;
  float    calPulses;   // kalibrácia: počet pulzov
  float    calMm;       // kalibrácia: prejdená dráha [mm]
  float    distMm;      // predvolená dráha [mm]
  uint32_t freq;        // rýchlosť [Hz]
  float    accel;       // akcelerácia [Hz/s], 0 = bez rampy
  float    decel;       // decelerácia [Hz/s], 0 = bez rampy
};
const uint32_t CFG_MAGIC = 0x53544D33;
Config cfg;

// ---------------- Stav ----------------
ESP8266WebServer server(80);

volatile uint32_t stepsRemaining = 0;
volatile bool     infiniteMode   = false;
volatile bool     running        = false;
volatile bool     pulseHigh      = false;

bool     enableState = false;
bool     dirCW       = true;
uint32_t lastSteps   = 1000;
String   lastMsg     = "";
bool     cfgDirty    = false;   // zápis do EEPROM sa robí až keď motor stojí

// Stav rampy (používa ISR)
volatile float    rampCur          = 0;      // aktuálna frekvencia [Hz]
volatile float    rampTarget       = 0;      // cieľová frekvencia [Hz]
volatile float    rampMin          = 0;      // štartovacia/koncová frekvencia [Hz]
volatile float    rampMin2         = 0;      // rampMin^2
volatile float    rampAccel        = 0;      // [Hz/s]
volatile float    rampDecel        = 0;      // [Hz/s]
volatile float    rampDecel2       = 0;      // 2 * decel
volatile bool     rampDecelerating = false;
volatile uint32_t halfTicks        = 0;      // pol-perióda v tickoch Timer1
volatile uint32_t curLoad          = 0;      // posledná zapísaná hodnota Timer1

// ---------------- Web GUI: spoločná hlavička ----------------
const char HTML_HEAD[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="sk">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Stepper ovládanie</title>
<style>
  body{font-family:system-ui,Arial,sans-serif;background:#111827;color:#e5e7eb;margin:0;padding:16px;display:flex;flex-direction:column;align-items:center}
  nav{display:flex;gap:8px;width:100%;max-width:420px;margin-bottom:12px}
  nav a{flex:1;text-align:center;padding:10px;border-radius:10px;background:#1f2937;color:#9ca3af;text-decoration:none;font-weight:600}
  nav a.on{background:#3b82f6;color:#fff}
  .card{width:100%;max-width:420px;background:#1f2937;border-radius:14px;padding:20px;box-shadow:0 4px 20px #0008;box-sizing:border-box}
  h1{font-size:1.3rem;margin:0 0 16px}
  .row{display:flex;justify-content:space-between;align-items:center;margin:16px 0}
  label{font-size:1rem}
  .sw{position:relative;width:64px;height:34px;flex:none}
  .sw input{opacity:0;width:0;height:0}
  .sl{position:absolute;inset:0;background:#4b5563;border-radius:34px;transition:.2s;cursor:pointer}
  .sl:before{content:"";position:absolute;height:26px;width:26px;left:4px;top:4px;background:#fff;border-radius:50%;transition:.2s}
  input:checked + .sl{background:#10b981}
  input:checked + .sl:before{transform:translateX(30px)}
  .dirsw input:checked + .sl{background:#3b82f6}
  input[type=number]{width:130px;padding:8px;border-radius:8px;border:1px solid #4b5563;background:#111827;color:#e5e7eb;font-size:1rem;text-align:right}
  button{width:48%;padding:12px;border:0;border-radius:10px;font-size:1rem;font-weight:600;cursor:pointer;color:#fff}
  #bStart{background:#10b981} #bStop{background:#ef4444}
  button:disabled{opacity:.4;cursor:not-allowed}
  .status{margin-top:18px;padding:12px;background:#111827;border-radius:10px;font-size:.95rem;line-height:1.6}
  .err{color:#f87171}
  small{color:#9ca3af}
  .cal{margin-top:18px;padding:12px;background:#111827;border-radius:10px;font-size:.9rem}
  .cal h2{font-size:1rem;margin:0 0 4px}
  .cal .row{margin:10px 0}
  .cal input[type=number]{width:110px}
  .cal .res{line-height:1.6;color:#9ca3af}
  .cal .res b{color:#e5e7eb}
  .pins{margin-top:18px;font-size:.9rem}
  .pins h2{font-size:1rem;margin:0 0 8px}
  .pins table{width:100%;border-collapse:collapse}
  .pins th,.pins td{text-align:left;padding:6px 8px;border-bottom:1px solid #374151}
  .pins th{color:#9ca3af;font-weight:600}
  .pins p{margin:8px 0 0;color:#9ca3af;font-size:.8rem}
</style>
<script>
const $ = id => document.getElementById(id);
let curFreq = 0, curPpmm = 0;

async function api(path){
  try{ const r = await fetch(path); return await r.json(); }
  catch(e){ return null; }
}

function baseStatus(s){
  let t = 'Stav: <b>' + (s.running ? 'BEŽÍ' : 'STOJÍ') + '</b> | BUSY: <b>' + (s.running ? '1' : '0') + '</b><br>' +
          'ENABLE: <b>' + (s.enable ? 'ON' : 'OFF') + '</b> | Smer: <b>' + (s.cw ? 'CW' : 'CCW') + '</b><br>';
  if(s.infinite) t += 'Režim: nepretržitý';
  else{
    t += 'Zostáva krokov: <b>' + s.remaining + '</b>';
    if(s.ppmm > 0) t += ' (' + (s.remaining / s.ppmm).toFixed(2) + ' mm)';
  }
  t += '<br>Frekvencia: <b>' + s.cur + ' Hz</b> (cieľ ' + s.freq + ' Hz)';
  if(s.msg) t += '<br><span class="err">' + s.msg + '</span>';
  return t;
}

function syncCommon(s){
  curFreq = s.freq; curPpmm = s.ppmm;
  const act = document.activeElement;
  if(act !== $('enable')) $('enable').checked = s.enable;
  if(act !== $('dir'))    $('dir').checked = !s.cw;
  $('dirTxt').textContent = s.cw ? 'CW' : 'CCW';
}

document.addEventListener('DOMContentLoaded', () => {
  document.querySelectorAll('nav a').forEach(a => {
    if(a.getAttribute('href') === location.pathname) a.classList.add('on');
  });
});
</script>
</head>
<body>
<nav><a href="/">Main</a><a href="/setting">Setting</a></nav>
)rawliteral";

// ---------------- Web GUI: stránka Main ----------------
const char HTML_MAIN[] PROGMEM = R"rawliteral(
<div class="card">
  <h1>Main</h1>

  <div class="row">
    <label>Dráha [mm]<br><small>predvolená dráha pre START</small></label>
    <input type="number" id="dist" min="0" step="any" value="10">
  </div>

  <div class="row">
    <label>ENABLE</label>
    <label class="sw"><input type="checkbox" id="enable"><span class="sl"></span></label>
  </div>

  <div class="row">
    <label>Smer: <b id="dirTxt">CW</b></label>
    <label class="sw dirsw"><input type="checkbox" id="dir"><span class="sl"></span></label>
  </div>
  <small>vypnuté = CW, zapnuté = CCW</small>

  <div class="row">
    <button id="bStart">START</button>
    <button id="bStop">STOP</button>
  </div>
  <small>Chod predvolenej dráhy možno spustiť aj vstupom START na GPIO (D6 / GPIO12).</small>

  <div class="status" id="status">Pripájam…</div>

  <div class="cal">
    <h2>Kalibrácia dráhy</h2>
    <small>Pošli známy počet pulzov (stránka Setting), zmeraj prejdenú dráhu a zadaj obe hodnoty.</small>
    <div class="row">
      <label>Počet pulzov</label>
      <input type="number" id="calPulses" min="1" step="1" value="1000">
    </div>
    <div class="row">
      <label>Prejdená dráha [mm]</label>
      <input type="number" id="calMm" min="0.001" step="any" value="10">
    </div>
    <div class="res">
      Kalibrácia: <b id="calRes">—</b><br>
      Zadaná dráha = <b id="stepsOut">—</b><br>
      Rýchlosť = <b id="speedMm">—</b>
    </div>
  </div>
</div>

<script>
let loaded = false;
const cfgIds = ['dist', 'calPulses', 'calMm'];

function cfgQuery(){
  return 'mm=' + encodeURIComponent($('dist').value) +
         '&cp=' + encodeURIComponent($('calPulses').value) +
         '&cm=' + encodeURIComponent($('calMm').value);
}

function calc(){
  const p = parseFloat($('calPulses').value);
  const m = parseFloat($('calMm').value);
  const d = parseFloat($('dist').value) || 0;
  if(p > 0 && m > 0){
    const k = p / m;
    $('calRes').textContent   = k.toFixed(3) + ' pulzov/mm (' + (1 / k).toFixed(5) + ' mm/pulz)';
    $('stepsOut').textContent = Math.round(d * k) + ' krokov';
    $('speedMm').textContent  = (curFreq / k).toFixed(3) + ' mm/s (' + curFreq + ' Hz, nastavuje sa v Setting)';
  }else{
    $('calRes').textContent = $('stepsOut').textContent = $('speedMm').textContent = '—';
  }
}

function render(s){
  if(!s){ $('status').textContent = 'Bez spojenia so zariadením'; return; }
  if(!loaded){
    $('dist').value = s.distMm;
    $('calPulses').value = s.calPulses;
    $('calMm').value = s.calMm;
    loaded = true;
  }
  syncCommon(s);
  $('bStart').disabled = !s.enable || s.running;
  $('status').innerHTML = baseStatus(s);
  calc();
}

async function refresh(){ render(await api('/api/status')); }

$('enable').onchange = async () => render(await api('/api/enable?v=' + ($('enable').checked ? 1 : 0)));
$('dir').onchange    = async () => render(await api('/api/dir?cw=' + ($('dir').checked ? 0 : 1)));
$('bStart').onclick  = async () => render(await api('/api/run?' + cfgQuery()));
$('bStop').onclick   = async () => render(await api('/api/stop'));

cfgIds.forEach(id => {
  $(id).addEventListener('input', calc);
  $(id).addEventListener('change', async () => render(await api('/api/cfg?' + cfgQuery())));
});

refresh();
setInterval(refresh, 500);
</script>
</body>
</html>
)rawliteral";

// ---------------- Web GUI: stránka Setting ----------------
const char HTML_SETTING[] PROGMEM = R"rawliteral(
<div class="card">
  <h1>Setting</h1>

  <div class="row">
    <label>ENABLE</label>
    <label class="sw"><input type="checkbox" id="enable"><span class="sl"></span></label>
  </div>

  <div class="row">
    <label>Smer: <b id="dirTxt">CW</b></label>
    <label class="sw dirsw"><input type="checkbox" id="dir"><span class="sl"></span></label>
  </div>
  <small>vypnuté = CW, zapnuté = CCW</small>

  <div class="row">
    <label>Počet krokov<br><small>0 = nepretržitý chod</small></label>
    <input type="number" id="steps" min="0" max="4000000000" value="1000">
  </div>

  <div class="row">
    <label>Rýchlosť [Hz]<br><small>1 – 20000 pulzov/s, platí aj pre Main</small></label>
    <input type="number" id="freq" min="1" max="20000" value="1000">
  </div>
  <small>Rýchlosť = <b id="speedMm">—</b></small>

  <div class="row">
    <label>Akcelerácia [Hz/s]<br><small>0 = bez rampy, štart od 100 Hz</small></label>
    <input type="number" id="acc" min="0" max="1000000" step="any" value="5000">
  </div>
  <small>Akcelerácia = <b id="accMm">—</b></small>

  <div class="row">
    <label>Decelerácia [Hz/s]<br><small>0 = bez rampy</small></label>
    <input type="number" id="dec" min="0" max="1000000" step="any" value="5000">
  </div>
  <small>Decelerácia = <b id="decMm">—</b></small>

  <div class="row">
    <button id="bStart">START</button>
    <button id="bStop">STOP</button>
  </div>

  <div class="status" id="status">Pripájam…</div>

  <div class="pins">
    <h2>Zapojenie signálov</h2>
    <table>
      <tr><th>Signál</th><th>Pin D1 mini</th></tr>
      <tr><td>ENABLE (výstup)</td><td>D1 (GPIO5)</td></tr>
      <tr><td>DIRECTION (výstup)</td><td>D2 (GPIO4)</td></tr>
      <tr><td>PULSE (výstup)</td><td>D5 (GPIO14)</td></tr>
      <tr><td>START (vstup)</td><td>D6 (GPIO12)</td></tr>
      <tr><td>BUSY (výstup)</td><td>D7 (GPIO13)</td></tr>
    </table>
    <p>Logika 3,3 V, spoločná zem (GND) s driverom.<br>
       START: spúšťa log.0 (spojiť na GND), interný pull-up.<br>
       BUSY: log.1 počas chodu motora, log.0 po jeho ukončení.</p>
  </div>
</div>

<script>
let loaded = false;
const clampFreq = v => Math.min(20000, Math.max(1, parseInt(v) || 1));
const clampAcc  = v => Math.min(1000000, Math.max(0, parseFloat(v) || 0));
const rampQuery = () => 'acc=' + clampAcc($('acc').value) + '&dec=' + clampAcc($('dec').value);

function updSpeed(){
  const f = parseFloat($('freq').value) || 0;
  const a = clampAcc($('acc').value);
  const d = clampAcc($('dec').value);
  $('speedMm').textContent = curPpmm > 0 ? (f / curPpmm).toFixed(3) + ' mm/s' : '—';
  $('accMm').textContent   = curPpmm > 0 ? (a / curPpmm).toFixed(3) + ' mm/s²' : '—';
  $('decMm').textContent   = curPpmm > 0 ? (d / curPpmm).toFixed(3) + ' mm/s²' : '—';
}

function render(s){
  if(!s){ $('status').textContent = 'Bez spojenia so zariadením'; return; }
  if(!loaded){
    $('steps').value = s.lastSteps;
    $('freq').value = s.freq;
    $('acc').value = s.acc;
    $('dec').value = s.dec;
    loaded = true;
  }
  syncCommon(s);
  $('bStart').disabled = !s.enable;
  $('status').innerHTML = baseStatus(s);
  updSpeed();
}

async function refresh(){ render(await api('/api/status')); }

$('enable').onchange = async () => render(await api('/api/enable?v=' + ($('enable').checked ? 1 : 0)));
$('dir').onchange    = async () => render(await api('/api/dir?cw=' + ($('dir').checked ? 0 : 1)));
$('bStart').onclick  = async () => {
  const steps = Math.max(0, parseInt($('steps').value) || 0);
  const freq  = clampFreq($('freq').value);
  $('freq').value = freq; $('steps').value = steps;
  $('acc').value = clampAcc($('acc').value);
  $('dec').value = clampAcc($('dec').value);
  render(await api('/api/start?steps=' + steps + '&freq=' + freq + '&' + rampQuery()));
};
$('bStop').onclick = async () => render(await api('/api/stop'));
$('freq').addEventListener('input', updSpeed);
['acc', 'dec'].forEach(id => {
  $(id).addEventListener('input', updSpeed);
  $(id).addEventListener('change', async () => {
    $(id).value = clampAcc($(id).value);
    render(await api('/api/cfg?' + rampQuery()));
  });
});
$('freq').addEventListener('change', async () => {
  const f = clampFreq($('freq').value);
  $('freq').value = f;
  render(await api('/api/cfg?freq=' + f));
});

refresh();
setInterval(refresh, 500);
</script>
</body>
</html>
)rawliteral";

// ---------------- EEPROM ----------------
void saveConfig() {
  EEPROM.put(0, cfg);
  EEPROM.commit();
}

void loadConfig() {
  EEPROM.get(0, cfg);
  bool ok = cfg.magic == CFG_MAGIC &&
            cfg.calPulses > 0 && cfg.calMm > 0 && cfg.distMm >= 0 &&
            cfg.freq >= FREQ_MIN && cfg.freq <= FREQ_MAX &&
            cfg.accel >= 0 && cfg.accel <= ACC_MAX &&
            cfg.decel >= 0 && cfg.decel <= ACC_MAX;
  if (!ok) {
    cfg.magic     = CFG_MAGIC;
    cfg.calPulses = 1000.0f;
    cfg.calMm     = 10.0f;
    cfg.distMm    = 10.0f;
    cfg.freq      = 1000;
    cfg.accel     = 5000.0f;
    cfg.decel     = 5000.0f;
    saveConfig();
  }
}

// ---------------- ISR pre Timer1 ----------------
void ICACHE_RAM_ATTR onTimer1() {
  if (!pulseHigh) {
    GPOS = (1 << PIN_PULSE);          // PULSE -> HIGH
    pulseHigh = true;
  } else {
    GPOC = (1 << PIN_PULSE);          // PULSE -> LOW
    pulseHigh = false;

    if (!infiniteMode) {
      if (stepsRemaining > 0) stepsRemaining--;
      if (stepsRemaining == 0) {
        timer1_disable();
        running = false;
        GPOC = (1 << PIN_BUSY_OUT);   // BUSY -> log.0 (koniec chodu)
        return;
      }
    }

    // --- Rampa: frekvencia pre ďalší krok (po každom dokončenom kroku) ---
    // v^2 = v0^2 + 2*a*krok  ->  pri jednom kroku: f += a / f
    float f  = rampCur;
    float nf = f;

    // Začiatok decelerácie: zostávajúce kroky <= brzdná dráha (f^2 - fMin^2) / (2*decel)
    if (!rampDecelerating && !infiniteMode && rampDecel2 > 0.0f &&
        (float)stepsRemaining * rampDecel2 <= f * f - rampMin2) {
      rampDecelerating = true;
    }

    if (rampDecelerating) {
      nf = f - rampDecel / f;
      if (nf < rampMin) nf = rampMin;
    } else if (f < rampTarget) {
      nf = f + rampAccel / f;
      if (nf > rampTarget) nf = rampTarget;
    }

    if (nf != f) {
      rampCur   = nf;
      halfTicks = (uint32_t)(TIMER_HALF_TICKS / nf);
    }
  }

  // Zápis novej pol-periódy. Odpočítame čas, ktorý už uplynul od posledného
  // reloadu (latencia ISR + výpočet), aby sa nepredlžovala perióda.
  uint32_t left = timer1_read();
  uint32_t e    = (curLoad > left) ? (curLoad - left) : 0;
  uint32_t w    = (halfTicks > e + 10) ? (halfTicks - e) : 10;
  curLoad = w;
  timer1_write(w);
}

// ---------------- Ovládanie motora ----------------
void applyEnable() {
  digitalWrite(PIN_ENABLE, enableState ? ENABLE_ACTIVE_LEVEL : !ENABLE_ACTIVE_LEVEL);
}

void applyDir() {
  digitalWrite(PIN_DIR, dirCW ? DIR_CW_LEVEL : !DIR_CW_LEVEL);
}

void stopPulses() {
  noInterrupts();
  timer1_disable();
  GPOC = (1 << PIN_PULSE);
  GPOC = (1 << PIN_BUSY_OUT);          // BUSY -> log.0
  pulseHigh = false;
  running = false;
  stepsRemaining = 0;
  infiniteMode = false;
  interrupts();
}

bool startPulses(uint32_t steps, uint32_t freq) {
  if (!enableState) {
    lastMsg = "Najprv zapni ENABLE";
    return false;
  }
  if (freq < FREQ_MIN) freq = FREQ_MIN;
  if (freq > FREQ_MAX) freq = FREQ_MAX;

  stopPulses();
  lastMsg   = "";
  lastSteps = steps;

  applyDir();
  delay(2);                            // DIR setup time pred prvým pulzom

  // Rampa: pri akcelerácii 0 ide motor hneď cieľovou rýchlosťou
  float target = (float)freq;
  float fMin   = (RAMP_START_FREQ < target) ? RAMP_START_FREQ : target;
  float startF = (cfg.accel > 0.0f) ? fMin : target;
  uint32_t ticks0 = (uint32_t)(TIMER_HALF_TICKS / startF);   // pol perióda

  noInterrupts();
  rampTarget       = target;
  rampMin          = fMin;
  rampMin2         = fMin * fMin;
  rampAccel        = cfg.accel;
  rampDecel        = cfg.decel;
  rampDecel2       = 2.0f * cfg.decel;
  rampCur          = startF;
  rampDecelerating = false;
  halfTicks        = ticks0;
  curLoad          = ticks0;
  infiniteMode     = (steps == 0);
  stepsRemaining   = steps;
  pulseHigh        = false;
  running          = true;
  GPOS = (1 << PIN_BUSY_OUT);          // BUSY -> log.1 (motor beží)
  timer1_write(ticks0);
  timer1_enable(TIM_DIV16, TIM_EDGE, TIM_LOOP);
  interrupts();
  return true;
}

// Chod predvolenej dráhy (z GUI aj z GPIO START)
bool runPreset() {
  if (running) {
    lastMsg = "Motor už beží";
    return false;
  }
  float steps = cfg.distMm * (cfg.calPulses / cfg.calMm);
  if (steps < 0.5f) {
    lastMsg = "Dráha dáva 0 krokov";
    return false;
  }
  if (steps > 4000000000.0f) {
    lastMsg = "Dráha je príliš dlhá";
    return false;
  }
  return startPulses((uint32_t)(steps + 0.5f), cfg.freq);
}

// ---------------- HTTP handlery ----------------
void sendStatus() {
  uint32_t rem;
  bool inf, run;
  noInterrupts();
  rem = stepsRemaining; inf = infiniteMode; run = running;
  interrupts();

  float ppmm = cfg.calPulses / cfg.calMm;

  String j = "{";
  j += "\"enable\":";      j += enableState ? "true" : "false";
  j += ",\"cw\":";         j += dirCW ? "true" : "false";
  j += ",\"running\":";    j += run ? "true" : "false";
  j += ",\"infinite\":";   j += inf ? "true" : "false";
  j += ",\"remaining\":";  j += rem;
  j += ",\"freq\":";       j += cfg.freq;
  j += ",\"cur\":";        j += String(run ? (float)rampCur : 0.0f, 0);
  j += ",\"acc\":";        j += String(cfg.accel, 1);
  j += ",\"dec\":";        j += String(cfg.decel, 1);
  j += ",\"lastSteps\":";  j += lastSteps;
  j += ",\"distMm\":";     j += String(cfg.distMm, 3);
  j += ",\"calPulses\":";  j += String(cfg.calPulses, 3);
  j += ",\"calMm\":";      j += String(cfg.calMm, 3);
  j += ",\"ppmm\":";       j += String(ppmm, 4);
  j += ",\"msg\":\"";      j += lastMsg;
  j += "\"}";
  server.send(200, "application/json", j);
}

void sendPage(PGM_P body) {
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/html", "");
  server.sendContent_P(HTML_HEAD);
  server.sendContent_P(body);
  server.sendContent("");
}

void handleMain()    { sendPage(HTML_MAIN); }
void handleSetting() { sendPage(HTML_SETTING); }

// Spracuje voliteľné parametre: mm, cp, cm, freq -> uloží do EEPROM pri zmene
void applyCfgArgs() {
  bool changed = false;

  if (server.hasArg("mm")) {
    float v = server.arg("mm").toFloat();
    if (v >= 0 && v != cfg.distMm) { cfg.distMm = v; changed = true; }
  }
  if (server.hasArg("cp")) {
    float v = server.arg("cp").toFloat();
    if (v > 0 && v != cfg.calPulses) { cfg.calPulses = v; changed = true; }
  }
  if (server.hasArg("cm")) {
    float v = server.arg("cm").toFloat();
    if (v > 0 && v != cfg.calMm) { cfg.calMm = v; changed = true; }
  }
  if (server.hasArg("freq")) {
    uint32_t f = strtoul(server.arg("freq").c_str(), nullptr, 10);
    if (f < FREQ_MIN) f = FREQ_MIN;
    if (f > FREQ_MAX) f = FREQ_MAX;
    if (f != cfg.freq) { cfg.freq = f; changed = true; }
  }
  if (server.hasArg("acc")) {
    float v = server.arg("acc").toFloat();
    if (v < 0) v = 0;
    if (v > ACC_MAX) v = ACC_MAX;
    if (v != cfg.accel) { cfg.accel = v; changed = true; }
  }
  if (server.hasArg("dec")) {
    float v = server.arg("dec").toFloat();
    if (v < 0) v = 0;
    if (v > ACC_MAX) v = ACC_MAX;
    if (v != cfg.decel) { cfg.decel = v; changed = true; }
  }
  // Zápis do flash počas chodu by mohol rozhodiť ISR, preto sa odloží do loop()
  if (changed) cfgDirty = true;
}

void handleCfg() {
  applyCfgArgs();
  sendStatus();
}

void handleEnable() {
  enableState = server.arg("v") == "1";
  if (!enableState) stopPulses();      // pri vypnutí ENABLE zastav pulzy
  applyEnable();
  sendStatus();
}

void handleDir() {
  dirCW = server.arg("cw") == "1";
  applyDir();
  sendStatus();
}

// Main: spusti predvolenú dráhu (parametre mm/cp/cm sa uložia)
void handleRun() {
  applyCfgArgs();
  runPreset();
  sendStatus();
}

// Setting: manuálny chod podľa krokov a frekvencie
void handleStart() {
  uint32_t steps = strtoul(server.arg("steps").c_str(), nullptr, 10);
  applyCfgArgs();                      // uloží aj "freq", ak je zadaná
  startPulses(steps, cfg.freq);
  sendStatus();
}

void handleStop() {
  stopPulses();
  lastMsg = "";
  sendStatus();
}

// ---------------- Vstup START (GPIO) ----------------
void pollStartInput() {
  static int      stable  = (START_ACTIVE_LEVEL == LOW) ? HIGH : LOW;
  static int      lastRaw = stable;
  static uint32_t tChange = 0;

  int raw = digitalRead(PIN_START_IN);
  if (raw != lastRaw) {
    lastRaw = raw;
    tChange = millis();
  }
  if (raw != stable && (millis() - tChange) >= START_DEBOUNCE_MS) {
    stable = raw;
    if (stable == START_ACTIVE_LEVEL) runPreset();
  }
}

// ---------------- Setup / loop ----------------
void setup() {
  Serial.begin(115200);

  EEPROM.begin(64);
  loadConfig();

  pinMode(PIN_ENABLE,   OUTPUT);
  pinMode(PIN_DIR,      OUTPUT);
  pinMode(PIN_PULSE,    OUTPUT);
  pinMode(PIN_BUSY_OUT, OUTPUT);
  pinMode(PIN_START_IN, START_ACTIVE_LEVEL == LOW ? INPUT_PULLUP : INPUT);
  digitalWrite(PIN_PULSE,    LOW);
  digitalWrite(PIN_BUSY_OUT, LOW);
  applyEnable();                       // driver na štarte vypnutý
  applyDir();

  timer1_attachInterrupt(onTimer1);

  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID, AP_PASS);
  Serial.print("AP IP: ");
  Serial.println(WiFi.softAPIP());

  server.on("/",           handleMain);
  server.on("/setting",    handleSetting);
  server.on("/api/status", sendStatus);
  server.on("/api/cfg",    handleCfg);
  server.on("/api/enable", handleEnable);
  server.on("/api/dir",    handleDir);
  server.on("/api/run",    handleRun);
  server.on("/api/start",  handleStart);
  server.on("/api/stop",   handleStop);
  server.begin();
}

void loop() {
  server.handleClient();
  pollStartInput();

  if (cfgDirty && !running) {          // zápis do EEPROM len keď motor stojí
    saveConfig();
    cfgDirty = false;
  }
}