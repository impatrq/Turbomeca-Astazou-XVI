/*
  Cluster de instrumentos - motor Astazou
  ESP32-WROOM-32 + BME280 + sensor de aceite resistivo + generador taquimetrico + 3x MAX6675

  ESQUELETO DE FIRMWARE: no probado en hardware. Contrastar cada medicion
  con instrumentos patron antes de usarlo como referencia.

  Libreria (Library Manager): "Adafruit BME280 Library" (instala Adafruit Unified Sensor)
  Placa: ESP32 Dev Module. Guardar en una carpeta llamada "astazou_cluster".

  PINOUT:
    GPIO27  -> Comparador taquimetrico (salida push-pull)
    GPIO34  -> Divisor presion de aceite (Vout)
    GPIO35  -> Referencia Vsup/2 (dos resistencias de 10k)
    GPIO21  -> SDA  (BME280) / Rele IN5
    GPIO22  -> SCL  (BME280) / Rele IN2
    GPIO18  -> SCK  (MAX6675 x3, compartido) / Rele IN7
    GPIO19  -> SO   (MAX6675 x3, compartido) / Rele IN6
    GPIO5   -> CS   (MAX6675 #0 - temperatura aceite) / Rele IN8
    GPIO16  -> CS   (MAX6675 #1 - termocupla K n1)
    GPIO17  -> CS   (MAX6675 #2 - termocupla K n2)
    GPIO23  -> Rele IN1  (HW-281, activo LOW)
    GPIO1   -> Rele IN3  (TX0 - desconectar al subir sketch)
    GPIO3   -> Rele IN4  (RX0 - desconectar al subir sketch)

  ADVERTENCIA: GPIO1 (TX0) y GPIO3 (RX0) comparten el Serial.
  Desconectar IN3 e IN4 del modulo rele antes de subir un sketch nuevo.
*/

#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Wire.h>
#include <SPI.h>
#include <Adafruit_BME280.h>

// ============================================================ Configuracion
const char* AP_SSID = "ASTAZOU-CLUSTER";
const char* AP_PASS = "aztazou2026";          // minimo 8 caracteres

// Pines. Solo ADC1 (GPIO32-39): el ADC2 no funciona con WiFi activo.
const int PIN_TACH   = 27;
const int PIN_OIL    = 34;
const int PIN_VSUP   = 35;
const int PIN_SDA    = 21;
const int PIN_SCL    = 22;
const int PIN_TC_SCK = 18;
const int PIN_TC_SO  = 19;
const int PIN_TC_CS[3] = {5, 16, 17};  // [0]=aceite  [1]=n1  [2]=n2

// ---- Modulo rele HW-281 (activo LOW: LOW=rele cerrado, HIGH=rele abierto)
// IN1=D23, IN2=D22, IN3=TX0(1), IN4=RX0(3), IN5=D21, IN6=D19, IN7=D18, IN8=D5
const int RELAY_PINS[8] = {23, 22, 1, 3, 21, 19, 18, 5};
const char* RELAY_NAMES[8] = {"R1","R2","R3","R4","R5","R6","R7","R8"};
bool relayState[8] = {false,false,false,false,false,false,false,false};

// ---- RPM
const float    RPM_PER_HZ = 30.0f;     // 300 rpm = 10 Hz  -> 1 rpm = 1/30 Hz
const float    RPM_100    = 33000.0f;  // rpm al 100 % N1  (CONFIRMAR con manual)
const uint32_t WINDOW_US  = 100000;    // ventana de promedio de frecuencia (100 ms)
const uint32_t TIMEOUT_US = 250000;    // sin pulsos -> 0 rpm (250 ms)
const int      RING_N     = 64;        // tamano del buffer circular (potencia de 2)

// ---- Presion de aceite
const float R_FIXED = 39.0f;           // ohm, resistencia fija del divisor (1 %, >=0.5 W)

struct Pt { float ohm; float bar; };
// REEMPLAZAR por la curva real del sensor (ohm -> bar)
// Ejemplo: 10 ohm = 0 bar, 120 ohm = 5 bar
const Pt OIL_CURVE[] = {
  {10.0f,  0.0f},
  {40.0f,  1.0f},
  {70.0f,  2.5f},
  {95.0f,  3.75f},
  {120.0f, 5.0f}
};
const int OIL_N = sizeof(OIL_CURVE) / sizeof(OIL_CURVE[0]);

// ============================================================ Estado global
WebServer server(80);
DNSServer  dns;
Adafruit_BME280 bme;
bool bmeOk = false;

float rpm    = 0;
float oilOhm = NAN, oilBar = NAN;
float envT   = NAN, envH = NAN, envP = NAN, envAlt = NAN;
float tcC[3] = {NAN, NAN, NAN};  // [0]=aceite  [1]=n1  [2]=n2  [grados C]

// ============================================================ RPM (ISR)
volatile uint32_t ring[RING_N];
volatile uint32_t pulseCount = 0;
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

void IRAM_ATTR onTachPulse() {
  portENTER_CRITICAL_ISR(&mux);
  ring[pulseCount & (RING_N - 1)] = micros();
  pulseCount++;
  portEXIT_CRITICAL_ISR(&mux);
}

float rawFrequency() {
  uint32_t snap[RING_N];
  uint32_t h;
  portENTER_CRITICAL(&mux);
  for (int i = 0; i < RING_N; i++) snap[i] = ring[i];
  h = pulseCount;
  portEXIT_CRITICAL(&mux);

  if (h < 2) return 0;
  uint32_t tNew = snap[(h - 1) & (RING_N - 1)];
  if ((uint32_t)(micros() - tNew) > TIMEOUT_US) return 0;

  int m = 1;
  uint32_t tOld = tNew;
  while (m < RING_N && (uint32_t)m < h) {
    uint32_t t = snap[(h - 1 - (uint32_t)m) & (RING_N - 1)];
    if ((uint32_t)(tNew - t) > WINDOW_US && m >= 2) break;
    tOld = t;
    m++;
  }
  uint32_t span = tNew - tOld;
  if (span == 0) return 0;
  return (m - 1) * 1.0e6f / (float)span;
}

void updateRpm() {
  float r = rawFrequency() * RPM_PER_HZ;
  if (r <= 0)      rpm = 0;
  else if (rpm <= 0) rpm = r;
  else               rpm += 0.4f * (r - rpm);  // filtro exponencial
}

// ============================================================ Presion de aceite
// Divisor: +3V3 -> R_FIXED -> GPIO34 -> sensor -> GND
// ratio = Vout / Vsup  =>  Rs = R_FIXED * ratio / (1 - ratio)
float readOilOhm() {
  const int N = 64;
  uint32_t a = 0, b = 0;
  for (int i = 0; i < N; i++) {
    a += analogReadMilliVolts(PIN_OIL);
    b += analogReadMilliVolts(PIN_VSUP);
  }
  float vout = a / (float)N;
  float vsup = 2.0f * b / (float)N;  // divisor 1:2 con dos 10k
  if (vsup < 500.0f) return NAN;     // referencia invalida
  float ratio = vout / vsup;
  if (ratio >= 0.985f) return INFINITY;  // sensor abierto
  return R_FIXED * ratio / (1.0f - ratio);
}

float ohmToBar(float ohm) {
  if (ohm <= OIL_CURVE[0].ohm) return OIL_CURVE[0].bar;
  for (int i = 1; i < OIL_N; i++) {
    if (ohm <= OIL_CURVE[i].ohm) {
      float f = (ohm - OIL_CURVE[i-1].ohm) / (OIL_CURVE[i].ohm - OIL_CURVE[i-1].ohm);
      return OIL_CURVE[i-1].bar + f * (OIL_CURVE[i].bar - OIL_CURVE[i-1].bar);
    }
  }
  return OIL_CURVE[OIL_N - 1].bar;
}

void updateOil() {
  float ohm = readOilOhm();
  oilOhm = ohm;
  if (!isfinite(ohm)) { oilBar = NAN; return; }
  float bar = ohmToBar(ohm);
  oilBar = isnan(oilBar) ? bar : oilBar + 0.3f * (bar - oilBar);
}

// ============================================================ BME280 (ambiente)
void updateEnv() {
  if (!bmeOk) return;
  if (!bme.takeForcedMeasurement()) return;
  envT   = bme.readTemperature();
  envH   = bme.readHumidity();
  envP   = bme.readPressure() / 100.0f;
  envAlt = 44330.0f * (1.0f - powf(envP / 1013.25f, 0.1903f));
}

// ============================================================ MAX6675 (termocupla tipo K)
// Trama 16 bits: [15]=0  [14:3]=temp (0.25 C/LSB)  [2]=1 si termocupla abierta
// Conversion tarda ~220 ms: leer cada >=300 ms
void updateTc(int i) {
  SPI.beginTransaction(SPISettings(1000000, MSBFIRST, SPI_MODE0));
  digitalWrite(PIN_TC_CS[i], LOW);
  uint16_t v = SPI.transfer16(0x0000);
  digitalWrite(PIN_TC_CS[i], HIGH);
  SPI.endTransaction();

  if (v == 0xFFFF || (v & 0x0004)) { tcC[i] = NAN; return; }  // sin chip o termocupla abierta
  float t = ((v >> 3) & 0x0FFF) * 0.25f;
  tcC[i] = isnan(tcC[i]) ? t : tcC[i] + 0.5f * (t - tcC[i]);  // filtro exponencial
}

// ============================================================ Pagina web
const char PAGE[] PROGMEM = R"rawliteral(
<!doctype html><html lang="es"><head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Cluster Astazou</title>
<style>
*{box-sizing:border-box;margin:0;padding:0}
body{background:#080c11;color:#dce6f0;font-family:system-ui,sans-serif}
header{padding:10px 14px;background:#0c1219;border-bottom:1px solid #1a2840;
       display:flex;align-items:center;gap:10px}
header span{font-size:15px;letter-spacing:.14em;text-transform:uppercase;color:#6aaee0;font-weight:600}
#st{font-size:11px;color:#ff5555;margin-left:auto}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(200px,1fr));gap:10px;padding:10px}
.card{background:#0d1520;border:1px solid #19283c;border-radius:16px;padding:14px;
      display:flex;flex-direction:column;align-items:center}
.ctitle{font-size:10px;text-transform:uppercase;letter-spacing:.12em;opacity:.5;margin-bottom:6px;align-self:flex-start}
canvas{display:block}
.dval{font-size:28px;font-weight:700;color:#e4f0ff;line-height:1;margin-top:4px}
.dsub{font-size:11px;opacity:.45;margin-top:3px}
.badge{font-size:9px;letter-spacing:.1em;text-transform:uppercase;padding:2px 7px;
       border-radius:20px;background:#0a2040;color:#4a9edd;border:1px solid #1a4070;margin-top:4px}
</style></head><body>
<header>
  <svg width="22" height="22" viewBox="0 0 24 24" fill="none" stroke="#6aaee0" stroke-width="1.6">
    <path d="M2 12 Q6 6 12 8 Q18 10 22 12 Q18 14 12 16 Q6 18 2 12Z"/>
    <circle cx="12" cy="12" r="2" fill="#6aaee0" stroke="none"/>
  </svg>
  <span>Cluster Astazou</span>
  <div id="st"></div>
</header>
<div class="grid">

  <!-- N1 -->
  <div class="card">
    <div class="ctitle">N1 — Velocidad turbina</div>
    <canvas id="g_n1" width="200" height="120"></canvas>
    <div class="dval" id="v_n1">--</div>
    <div class="dsub" id="v_rpm">-- rpm</div>
  </div>

  <!-- Presion aceite -->
  <div class="card">
    <div class="ctitle">Presión de aceite</div>
    <canvas id="g_oil" width="200" height="120"></canvas>
    <div class="dval" id="v_oil">--</div>
    <div class="dsub" id="v_ohm">--</div>
  </div>

  <!-- Temp aceite -->
  <div class="card">
    <div class="ctitle">Temperatura aceite</div>
    <canvas id="g_toil" width="200" height="120"></canvas>
    <div class="dval" id="v_toil">--</div>
    <div class="dsub">°C</div>
  </div>

  <!-- TIT (tc1) -->
  <div class="card">
    <div class="ctitle">TIT — Turbine Inlet Temp.</div>
    <canvas id="g_tc1" width="200" height="120"></canvas>
    <div class="dval" id="v_tc1">--</div>
    <div class="dsub">°C</div>
  </div>

  <!-- TOT (tc2) -->
  <div class="card">
    <div class="ctitle">TOT — Turbine Outlet Temp.</div>
    <canvas id="g_tc2" width="200" height="120"></canvas>
    <div class="dval" id="v_tc2">--</div>
    <div class="dsub">°C</div>
  </div>

  <!-- Temperatura ambiente -->
  <div class="card">
    <div class="ctitle">Temperatura ambiente</div>
    <canvas id="g_t" width="200" height="120"></canvas>
    <div class="dval" id="v_t">--</div>
    <div class="dsub">°C</div>
  </div>

  <!-- Humedad -->
  <div class="card">
    <div class="ctitle">Humedad relativa</div>
    <canvas id="g_h" width="200" height="120"></canvas>
    <div class="dval" id="v_h">--</div>
    <div class="dsub">%</div>
  </div>

  <!-- Altimetro -->
  <div class="card">
    <div class="ctitle">Altímetro</div>
    <canvas id="g_alt" width="200" height="200"></canvas>
    <div class="dval" id="v_alt">--</div>
    <div class="dsub">metros</div>
    <div class="badge">QNH 1013 hPa</div>
  </div>

  <!-- Variometro de presion (barómetro estilo avion) -->
  <div class="card">
    <div class="ctitle">Presión barométrica</div>
    <canvas id="g_baro" width="200" height="200"></canvas>
    <div class="dval" id="v_p">--</div>
    <div class="dsub">hPa</div>
    <div class="badge">QFE</div>
  </div>

</div>
<script>
const $=id=>document.getElementById(id);

// ── Gauge semicircular (RPM, presion aceite, temperaturas, humedad) ──────────
function gauge(id, val, min, max, zones){
  const c=$(id), x=c.getContext('2d'), W=c.width, H=c.height;
  const cx=W/2, cy=H-10, r=H-28;
  if(val==null) val=min;
  const f=Math.max(0,Math.min(1,(val-min)/(max-min)));
  x.clearRect(0,0,W,H);

  // fondo
  x.lineWidth=14; x.lineCap='round'; x.strokeStyle='#131e2e';
  x.beginPath(); x.arc(cx,cy,r,Math.PI,2*Math.PI); x.stroke();

  // zonas
  if(zones){
    zones.forEach(z=>{
      const a0=Math.PI+Math.max(0,Math.min(1,(z.f-min)/(max-min)))*Math.PI;
      const a1=Math.PI+Math.max(0,Math.min(1,(z.t-min)/(max-min)))*Math.PI;
      x.strokeStyle=z.c; x.lineWidth=14;
      x.beginPath(); x.arc(cx,cy,r,a0,a1); x.stroke();
    });
  } else {
    const g=x.createLinearGradient(cx-r,cy,cx+r,cy);
    g.addColorStop(0,'#2196f3'); g.addColorStop(0.55,'#4caf50'); g.addColorStop(1,'#f44336');
    x.strokeStyle=g; x.lineWidth=14;
    x.beginPath(); x.arc(cx,cy,r,Math.PI,Math.PI+f*Math.PI); x.stroke();
  }

  // marcas min/max
  x.fillStyle='rgba(255,255,255,.3)'; x.font='9px system-ui';
  x.textAlign='left';  x.fillText(min, 4, H-2);
  x.textAlign='right'; x.fillText(max, W-4, H-2);

  // aguja
  const ang=Math.PI+f*Math.PI;
  x.strokeStyle='#fff'; x.lineWidth=2.5; x.lineCap='round';
  x.beginPath(); x.moveTo(cx,cy);
  x.lineTo(cx+Math.cos(ang)*(r-5), cy+Math.sin(ang)*(r-5)); x.stroke();
  x.fillStyle='#fff'; x.beginPath(); x.arc(cx,cy,4,0,2*Math.PI); x.fill();
}

// ── Instrumento circular tipo avion (altimetro / barometro) ──────────────────
function roundInstrument(id, val, min, max, label, ticks, decim){
  const c=$(id), x=c.getContext('2d'), W=c.width, H=c.height;
  const cx=W/2, cy=H/2, r=W/2-8;
  if(val==null) val=min;
  x.clearRect(0,0,W,H);

  // fondo
  x.fillStyle='#0a1520';
  x.beginPath(); x.arc(cx,cy,r,0,2*Math.PI); x.fill();
  x.strokeStyle='#243550'; x.lineWidth=2;
  x.beginPath(); x.arc(cx,cy,r,0,2*Math.PI); x.stroke();

  // aro exterior
  x.strokeStyle='#2a4060'; x.lineWidth=6;
  x.beginPath(); x.arc(cx,cy,r-3,0,2*Math.PI); x.stroke();

  // marcas y numeros
  const range=max-min;
  for(let i=0;i<=ticks;i++){
    const a=-Math.PI/2 + (i/ticks)*2*Math.PI;
    const isMaj=(i%Math.round(ticks/10)===0);
    const r0=isMaj?r-16:r-10, r1=r-6;
    x.strokeStyle=isMaj?'rgba(255,255,255,.8)':'rgba(255,255,255,.3)';
    x.lineWidth=isMaj?2:1;
    x.beginPath();
    x.moveTo(cx+Math.cos(a)*r0, cy+Math.sin(a)*r0);
    x.lineTo(cx+Math.cos(a)*r1, cy+Math.sin(a)*r1);
    x.stroke();
    if(isMaj){
      const v=(min+i/ticks*range);
      x.fillStyle='rgba(200,220,255,.7)'; x.font='bold 10px system-ui'; x.textAlign='center';
      x.fillText(v.toFixed(0), cx+Math.cos(a)*(r-26), cy+Math.sin(a)*(r-26)+4);
    }
  }

  // label central
  x.fillStyle='rgba(100,160,220,.6)'; x.font='10px system-ui'; x.textAlign='center';
  x.fillText(label, cx, cy+r*0.45);

  // aguja principal
  const f=Math.max(0,Math.min(1,(val-min)/range));
  const ang=-Math.PI/2 + f*2*Math.PI;
  x.save(); x.translate(cx,cy); x.rotate(ang);
  x.strokeStyle='#fff'; x.lineWidth=2.5; x.lineCap='round';
  x.beginPath(); x.moveTo(0, r*0.15); x.lineTo(0, -(r-20)); x.stroke();
  x.strokeStyle='rgba(255,80,80,.8)'; x.lineWidth=2;
  x.beginPath(); x.moveTo(0,0); x.lineTo(0, r*0.22); x.stroke();
  x.restore();

  // eje central
  x.fillStyle='#1e3050';
  x.beginPath(); x.arc(cx,cy,6,0,2*Math.PI); x.fill();
  x.strokeStyle='#4a7aaa'; x.lineWidth=1.5;
  x.beginPath(); x.arc(cx,cy,6,0,2*Math.PI); x.stroke();
}

async function tick(){
  try{
    const d=await(await fetch('/data',{cache:'no-store'})).json();

    // N1
    gauge('g_n1', d.n1, 0, 110, [
      {f:0,  t:70,  c:'#1565c0'},
      {f:70, t:95,  c:'#2e7d32'},
      {f:95, t:103, c:'#f57f17'},
      {f:103,t:110, c:'#c62828'}
    ]);
    $('v_n1').textContent = d.n1==null ? 'SENSOR' : d.n1.toFixed(1)+' %';
    $('v_rpm').textContent = d.rpm==null ? '-- rpm' : Math.round(d.rpm)+' rpm';

    // Presion aceite
    gauge('g_oil', d.oil, 0, 6, [
      {f:0,  t:1,  c:'#c62828'},
      {f:1,  t:2,  c:'#f57f17'},
      {f:2,  t:5,  c:'#2e7d32'},
      {f:5,  t:6,  c:'#f57f17'}
    ]);
    $('v_oil').textContent = d.oil==null ? 'SENSOR' : d.oil.toFixed(2)+' bar';
    $('v_ohm').textContent = d.ohm==null ? 'abierto' : d.ohm.toFixed(1)+' Ω';

    // Temp aceite
    gauge('g_toil', d.toil, 0, 150, [
      {f:0,   t:40,  c:'#1565c0'},
      {f:40,  t:110, c:'#2e7d32'},
      {f:110, t:130, c:'#f57f17'},
      {f:130, t:150, c:'#c62828'}
    ]);
    $('v_toil').textContent = d.toil==null ? 'SENSOR' : d.toil.toFixed(0)+' °C';

    // TIT
    gauge('g_tc1', d.tc1, 0, 800, [
      {f:0,   t:400, c:'#1565c0'},
      {f:400, t:650, c:'#2e7d32'},
      {f:650, t:750, c:'#f57f17'},
      {f:750, t:800, c:'#c62828'}
    ]);
    $('v_tc1').textContent = d.tc1==null ? 'SENSOR' : d.tc1.toFixed(0)+' °C';

    // TOT
    gauge('g_tc2', d.tc2, 0, 800, [
      {f:0,   t:400, c:'#1565c0'},
      {f:400, t:650, c:'#2e7d32'},
      {f:650, t:750, c:'#f57f17'},
      {f:750, t:800, c:'#c62828'}
    ]);
    $('v_tc2').textContent = d.tc2==null ? 'SENSOR' : d.tc2.toFixed(0)+' °C';

    // Temperatura ambiente
    gauge('g_t', d.t, -10, 50, null);
    $('v_t').textContent = d.t==null ? '--' : d.t.toFixed(1)+' °C';

    // Humedad
    gauge('g_h', d.h, 0, 100, [
      {f:0,  t:20,  c:'#f57f17'},
      {f:20, t:80,  c:'#2e7d32'},
      {f:80, t:100, c:'#1565c0'}
    ]);
    $('v_h').textContent = d.h==null ? '--' : d.h.toFixed(0)+' %';

    // Altimetro (0–3000 m, QNH 1013)
    roundInstrument('g_alt', d.alt, 0, 3000, 'ALT  m', 60, 0);
    $('v_alt').textContent = d.alt==null ? '--' : Math.round(d.alt)+' m';

    // Barometro QFE (950–1050 hPa)
    roundInstrument('g_baro', d.p, 950, 1050, 'hPa', 40, 1);
    $('v_p').textContent = d.p==null ? '--' : d.p.toFixed(1)+' hPa';

    $('st').textContent='';
  } catch(e){
    $('st').textContent='SIN DATOS';
  }
}
setInterval(tick,250); tick();

// ── Botonera reles ────────────────────────────────────────────────────────────
const RNAMES = ['R1','R2','R3','R4','R5','R6','R7','R8'];
const rg = $('relay-grid');
let rState = [0,0,0,0,0,0,0,0];
let rBusy  = [false,false,false,false,false,false,false,false];

RNAMES.forEach((name,i)=>{
  const btn = document.createElement('button');
  btn.id = 'rb'+i;
  btn.textContent = name;
  btn.style.cssText = `
    width:100%;padding:18px 6px;border-radius:50px;border:3px solid #1a3050;
    background:#0d1a28;cursor:pointer;font-size:15px;font-weight:700;
    color:#8ab0d0;letter-spacing:.08em;transition:all .15s;outline:none`;
  btn.onclick = async ()=>{
    if(rBusy[i]) return;
    rBusy[i]=true;
    const nv = rState[i] ? 0 : 1;
    try{
      await fetch('/relay?n='+i+'&v='+nv);
      rState[i]=nv;
      updateBtn(i);
    }catch(e){}
    rBusy[i]=false;
  };
  rg.appendChild(btn);
});

function updateBtn(i){
  const btn=$('rb'+i);
  if(rState[i]){
    btn.style.background='#0a2e10';
    btn.style.borderColor='#2e7d32';
    btn.style.color='#66bb6a';
    btn.style.boxShadow='0 0 12px #2e7d3288';
  } else {
    btn.style.background='#2a0a0a';
    btn.style.borderColor='#7f1010';
    btn.style.color='#ef5350';
    btn.style.boxShadow='0 0 8px #7f101044';
  }
}

// Sincronizar estado al cargar
async function syncRelays(){
  try{
    const s=await(await fetch('/relaystate',{cache:'no-store'})).json();
    rState=s; s.forEach((_,i)=>updateBtn(i));
  }catch(e){}
}
syncRelays();
</script>
</body></html>
)rawliteral";

// ============================================================ Endpoints
String num(float v, int d) { return isfinite(v) ? String(v, d) : String("null"); }

void handleData() {
  String s = "{";
  s += "\"rpm\":"  + num(rpm, 0);
  s += ",\"n1\":"  + num(rpm / RPM_100 * 100.0f, 1);
  s += ",\"oil\":" + num(oilBar, 2);
  s += ",\"ohm\":" + num(oilOhm, 1);
  s += ",\"toil\":" + num(tcC[0], 1);
  s += ",\"tc1\":" + num(tcC[1], 1);
  s += ",\"tc2\":" + num(tcC[2], 1);
  s += ",\"t\":"   + num(envT, 1);
  s += ",\"h\":"   + num(envH, 0);
  s += ",\"p\":"   + num(envP, 1);
  s += ",\"alt\":" + num(envAlt, 0);
  s += "}";
  server.send(200, "application/json", s);
}

void handleRelay() {
  if (!server.hasArg("n") || !server.hasArg("v")) {
    server.send(400, "text/plain", "bad request");
    return;
  }
  int n = server.arg("n").toInt();   // 0-7
  int v = server.arg("v").toInt();   // 0=apagar 1=encender
  if (n < 0 || n > 7) { server.send(400, "text/plain", "bad index"); return; }
  relayState[n] = (v == 1);
  digitalWrite(RELAY_PINS[n], relayState[n] ? LOW : HIGH);  // activo LOW
  server.send(200, "text/plain", "ok");
}

void handleRelayState() {
  String s = "[";
  for (int i = 0; i < 8; i++) {
    s += relayState[i] ? "1" : "0";
    if (i < 7) s += ",";
  }
  s += "]";
  server.send(200, "application/json", s);
}

void handleRoot() { server.send_P(200, "text/html; charset=utf-8", PAGE); }

// ============================================================ Setup / Loop
void setup() {
  Serial.begin(115200);

  pinMode(2, OUTPUT);
  digitalWrite(2, HIGH);   // LED azul encendido fijo

  // Modulo rele HW-281: todos apagados al arrancar (HIGH = rele abierto)
  for (int i = 0; i < 8; i++) {
    pinMode(RELAY_PINS[i], OUTPUT);
    digitalWrite(RELAY_PINS[i], HIGH);
  }

  pinMode(PIN_TACH, INPUT);
  attachInterrupt(digitalPinToInterrupt(PIN_TACH), onTachPulse, RISING);

  analogReadResolution(12);
  analogSetPinAttenuation(PIN_OIL,  ADC_11db);
  analogSetPinAttenuation(PIN_VSUP, ADC_11db);

  Wire.begin(PIN_SDA, PIN_SCL);

  for (int i = 0; i < 3; i++) {
    pinMode(PIN_TC_CS[i], OUTPUT);
    digitalWrite(PIN_TC_CS[i], HIGH);
  }
  SPI.begin(PIN_TC_SCK, PIN_TC_SO, -1, -1);

  bmeOk = bme.begin(0x76) || bme.begin(0x77);
  if (bmeOk) {
    bme.setSampling(Adafruit_BME280::MODE_FORCED,
                    Adafruit_BME280::SAMPLING_X1,
                    Adafruit_BME280::SAMPLING_X1,
                    Adafruit_BME280::SAMPLING_X1,
                    Adafruit_BME280::FILTER_OFF);
    Serial.println("BME280 OK");
  } else {
    Serial.println("BME280 no encontrado — verifica I2C");
  }

  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID, AP_PASS);
  Serial.print("AP listo. Conectarse a: ");
  Serial.println(AP_SSID);
  Serial.print("Abrir en el celular: http://");
  Serial.println(WiFi.softAPIP());

  server.on("/",           handleRoot);
  server.on("/data",       handleData);
  server.on("/relay",      handleRelay);
  server.on("/relaystate", handleRelayState);
  server.onNotFound(handleRoot);   // cualquier URL desconocida -> pagina principal
  server.begin();

  dns.start(53, "*", WiFi.softAPIP());  // redirige CUALQUIER dominio a este ESP32
  Serial.println("Servidor HTTP iniciado");
}

void loop() {
  static uint32_t tRpm = 0, tOil = 0, tEnv = 0, tTot = 0;
  dns.processNextRequest();
  server.handleClient();

  uint32_t ms = millis();
  if (ms - tRpm >= 100)  { tRpm = ms; updateRpm(); }
  if (ms - tOil >= 200)  { tOil = ms; updateOil(); }
  if (ms - tEnv >= 2000) { tEnv = ms; updateEnv(); }
  if (ms - tTot >= 300)  { tTot = ms;
    for (int i = 0; i < 3; i++) updateTc(i);
  }
}
