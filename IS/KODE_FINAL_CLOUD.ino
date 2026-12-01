#include <ESP32Servo.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <WebServer.h>
#include <WiFiClientSecure.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
// ================= WIFI, TELEGRAM, CLOUD =================
#define WIFI_SSID     "apa nyak"
#define WIFI_PASSWORD "gataunyak"
#define BOT_TOKEN     "8935109022:AAGh4SnSxs8YATreCu88T-bWO4xm47JbfmY"
#define CHAT_ID       "5574789030"
// Backend dashboard (SoftDev/backend). Isi API_KEY sama dengan API_KEY di server.
#define BACKEND_URL   "http://10.60.20.130:3000"
#define API_KEY       "KODE_IOT_SECRET_KEY_2024"
// ================= PIN =================
#define FLAME_PIN   13  // KY-026 D0
#define FLAME_A_PIN 34  // KY-026 A0 (hanya untuk monitoring)
#define RELAY_PIN   27  // Relay IN (dipindah dari D15 - strapping pin)
#define SERVO1_PIN  19  // Servo arah pompa
#define SERVO2_PIN  22  // Servo scanner flame
#define BUZZER_PIN  26
// KY-026: D0 = HIGH saat ada api, LOW saat aman
const int FLAME_ACTIVE_LEVEL = HIGH;
// ================= RELAY =================
// Modul relay umum (low level trigger) AKTIF LOW:
//   LOW  = relay ON  (pompa nyala)
//   OFF  = pin dilepas (INPUT) -> relay pasti mati walau VCC relay 5V
// Jika pompa tidak pernah menyala saat ada api, ubah menjadi false.
// Pompa: COM dan NO (bukan NC).
const bool RELAY_ACTIVE_LOW = true;
const int RELAY_ON_LEVEL  = RELAY_ACTIVE_LOW ? LOW  : HIGH;
const int RELAY_OFF_LEVEL = RELAY_ACTIVE_LOW ? HIGH : LOW;
const int SERVO1_HOME = 90;
const unsigned long SERVO_INTERVAL_MS = 20;
const unsigned long FIRE_CONFIRM_MS = 100;
const unsigned long FIRE_CLEAR_MS = 200;
const unsigned long AIM_TIME_MS = 500;
const unsigned long SPRAY_DELAY_MS = 500;   // jeda setelah servo pompa sampai di sudut api
const unsigned long TELEGRAM_COOLDOWN_MS = 30000;
const unsigned long TELEGRAM_RETRY_MS = 5000;   // ulang cepat jika notifikasi gagal
const unsigned long WIFI_RETRY_MS = 15000;
// ================= RIWAYAT & CLOUD =================
// Setiap sampel masuk buffer RAM lebih dulu, lalu cloudTask mengirimnya.
// Saat WiFi/server putus sampel menumpuk, lalu dikirim berurutan setelah
// tersambung lagi. Buffer hilang jika ESP32 restart/mati listrik.
const int BUFFER_SIZE = 1200;                       // ~19 KB RAM
const unsigned long SAMPLE_ONLINE_MS  = 2000;       // interval sampel saat cloud OK
const unsigned long SAMPLE_OFFLINE_MS = 10000;      // lebih jarang saat offline (buffer ~3 jam)
const unsigned long CLOUD_OK_WINDOW_MS = 15000;     // dianggap online jika POST sukses < 15 dtk lalu
const int CLOUD_BATCH = 20;                         // maks sampel per POST
// Status notifikasi Telegram untuk kejadian api saat ini
enum NotifStatus : uint8_t {
  NOTIF_NONE = 0,     // tidak ada api / belum perlu
  NOTIF_PENDING = 1,  // sedang dikirim
  NOTIF_SENT = 2,     // Telegram menerima pesan (HTTP 200)
  NOTIF_FAILED = 3    // gagal (WiFi putus / token salah); dicoba ulang
};
Servo servo1;
Servo servo2;
WebServer server(80);
enum State { SCANNING, AIMING, WAIT_SPRAY, SPRAYING };
State state = SCANNING;
int servo1Angle = SERVO1_HOME;
int servo2Angle = 0;
int servo2Dir = 1;
int aimStartAngle = SERVO1_HOME;
int fireAngle = 0;
int flameRaw = LOW;
int flameAnalog = 0;
bool rawFire = false;
bool previousRawFire = false;
bool fireDetected = false;
bool pumpRunning = false;
bool buzzerActive = false;     // alarm aktif (bukan fase bunyi/jeda)
bool ipPrinted = false;
bool servo1AtTarget = false;   // true jika servo pompa sudah di sudut api
volatile uint8_t notifStatus = NOTIF_NONE;
volatile unsigned long lastCloudOkAt = 0;   // millis() POST terakhir yang sukses
unsigned long rawChangedAt = 0;
unsigned long stateStart = 0;
unsigned long lastServoUpdate = 0;
unsigned long servo1ReachedAt = 0;
unsigned long lastTelegramAt = 0;
unsigned long lastWiFiRetry = 0;
unsigned long lastDebugAt = 0;
struct TelegramEvent {
  bool fire;
  int angle;
  bool startup;          // true = pesan "sistem aktif"
  unsigned long detik;   // detik sejak boot saat kejadian
};
QueueHandle_t telegramQueue = nullptr;
SemaphoreHandle_t httpsLock = nullptr;   // satu koneksi TLS pada satu waktu (hemat RAM)
// ================= BUFFER SAMPEL =================
struct Sample {
  uint32_t seq;      // nomor urut naik terus
  uint32_t ms;       // millis() saat sampel diambil
  int16_t angle;     // sudut api, -1 jika tidak ada api
  uint8_t fire;
  uint8_t pump;
  uint8_t buzzer;
  uint8_t notif;
};
Sample sampleBuf[BUFFER_SIZE];
int bufHead = 0;
int bufCount = 0;
uint32_t nextSeq = 1;
uint32_t droppedSamples = 0;
portMUX_TYPE bufMux = portMUX_INITIALIZER_UNLOCKED;
void pushSample(Sample s) {
  portENTER_CRITICAL(&bufMux);
  s.seq = nextSeq++;
  if (bufCount == BUFFER_SIZE) {      // penuh: buang yang paling lama
    bufHead = (bufHead + 1) % BUFFER_SIZE;
    bufCount--;
    droppedSamples++;
  }
  sampleBuf[(bufHead + bufCount) % BUFFER_SIZE] = s;
  bufCount++;
  portEXIT_CRITICAL(&bufMux);
}
// Salin sampel terlama (tanpa menghapus). Dihapus setelah POST sukses.
int peekSamples(Sample* out, int maxCount) {
  portENTER_CRITICAL(&bufMux);
  int n = bufCount < maxCount ? bufCount : maxCount;
  for (int i = 0; i < n; i++) out[i] = sampleBuf[(bufHead + i) % BUFFER_SIZE];
  portEXIT_CRITICAL(&bufMux);
  return n;
}
// Hapus semua sampel dengan seq <= lastSeq (aman walau buffer sempat overflow)
int dropThrough(uint32_t lastSeq) {
  portENTER_CRITICAL(&bufMux);
  while (bufCount > 0 && sampleBuf[bufHead].seq <= lastSeq) {
    bufHead = (bufHead + 1) % BUFFER_SIZE;
    bufCount--;
  }
  int left = bufCount;
  portEXIT_CRITICAL(&bufMux);
  return left;
}
int queuedSamples() {
  portENTER_CRITICAL(&bufMux);
  int n = bufCount;
  portEXIT_CRITICAL(&bufMux);
  return n;
}
bool cloudRecentlyOk(unsigned long now) {
  unsigned long at = lastCloudOkAt;
  return at != 0 && (now - at) < CLOUD_OK_WINDOW_MS;
}
// Catat sampel saat ada perubahan, atau berkala jika tidak ada perubahan
void recordSample(unsigned long now) {
  static uint8_t lastFire = 255, lastPump = 255, lastBuzzer = 255, lastNotif = 255;
  static int16_t lastAngle = -2;
  static unsigned long lastAt = 0;
  uint8_t fire = (fireDetected && rawFire) ? 1 : 0;
  int16_t angle = (fire && state != SCANNING) ? fireAngle : -1;
  uint8_t pump = pumpRunning ? 1 : 0;
  uint8_t buzzer = buzzerActive ? 1 : 0;
  uint8_t notif = fire ? notifStatus : NOTIF_NONE;
  bool changed = fire != lastFire || pump != lastPump || buzzer != lastBuzzer ||
                 notif != lastNotif || angle != lastAngle;
  unsigned long interval = cloudRecentlyOk(now) ? SAMPLE_ONLINE_MS : SAMPLE_OFFLINE_MS;
  if (!changed && now - lastAt < interval) return;
  lastAt = now;
  lastFire = fire; lastPump = pump; lastBuzzer = buzzer;
  lastNotif = notif; lastAngle = angle;
  Sample s = {0, (uint32_t)now, angle, fire, pump, buzzer, notif};
  pushSample(s);
}
// ================= DASHBOARD =================
const char HTML_DASHBOARD[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="id">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Monitoring Kebakaran IPBL</title>
<style>
body{font-family:Arial,sans-serif;background:#121212;color:#eee;
text-align:center;margin:0;padding:24px}
main{max-width:750px;margin:auto}
h1{color:#ff9800}
.grid{display:flex;flex-wrap:wrap;gap:18px}
.card{background:#222;border-radius:14px;padding:24px;flex:1;
min-width:200px;border-top:5px solid #4caf50}
.value{font-size:26px;font-weight:bold;margin:20px 0}
.danger{border-color:#f44336}
.warning{border-color:#ff9800}
small{color:#aaa}
</style>
</head>
<body>
<main>
<h1>Monitoring Kebakaran</h1>
<div class="grid">
<div class="card" id="flame-card">
<h3>Sensor Flame</h3>
<div class="value" id="flame">Memuat...</div>
<p id="raw">DO: -</p>
<p id="analog">A0: -</p>
</div>
<div class="card" id="pump-card">
<h3>Perintah Pompa</h3>
<div class="value" id="pump">Memuat...</div>
<p id="relay">Level relay: -</p>
</div>
</div>
<p id="scanner">Scanner: -</p>
<p id="servo">Sudut servo: -</p>
<p id="mode">Mode: -</p>
<small>Status menunjukkan perintah ESP32,
bukan pengukuran gerakan atau pompa fisik.</small>
</main>
<script>
async function updateData(){
  try{
    const response=await fetch('/data',{cache:'no-store'});
    const data=await response.json();
    document.getElementById('flame').textContent=
      data.fire?'API TERDETEKSI':'AMAN';
    document.getElementById('flame-card').className=
      data.fire?'card danger':'card';
    document.getElementById('pump').textContent=
      data.pump?'MENYALA':'MATI';
    document.getElementById('pump-card').className=
      data.pump?'card warning':'card';
    document.getElementById('raw').textContent='DO sensor: '+data.raw;
    document.getElementById('analog').textContent='A0 sensor: '+data.analog;
    document.getElementById('relay').textContent=
      'Level perintah relay: '+data.relay;
    document.getElementById('scanner').textContent=
      'Scanner: '+(data.scanning?'MENYAPU':'BERHENTI');
    document.getElementById('servo').textContent=
      'Flame: '+data.angle+' derajat | Pompa: '+
      data.pumpAngle+' derajat';
    document.getElementById('mode').textContent='Mode: '+data.mode;
  }catch(error){
    document.getElementById('mode').textContent='Koneksi terputus';
  }
}
updateData();
setInterval(updateData,500);
</script>
</body>
</html>
)rawliteral";
const char* modeName() {
  switch (state) {
    case SCANNING:   return "MEMINDAI";
    case AIMING:     return "MENGARAHKAN SERVO POMPA";
    case WAIT_SPRAY: return "MENUNGGU SERVO POMPA STABIL";
    case SPRAYING:   return "MENYEMPROT";
  }
  return "-";
}
bool scannerMoving() {
  return state == SCANNING && !rawFire && !fireDetected;
}
void handleRoot() {
  server.send_P(200, "text/html; charset=utf-8", HTML_DASHBOARD);
}
void handleData() {
  String json = "{\"fire\":";
  json += fireDetected ? "true" : "false";
  json += ",\"pump\":";
  json += pumpRunning ? "true" : "false";
  json += ",\"scanning\":";
  json += scannerMoving() ? "true" : "false";
  json += ",\"raw\":" + String(flameRaw);
  json += ",\"analog\":" + String(flameAnalog);
  json += ",\"relay\":";
  json += String(pumpRunning ? RELAY_ON_LEVEL : RELAY_OFF_LEVEL);
  json += ",\"angle\":" + String(servo2Angle);
  json += ",\"pumpAngle\":" + String(servo1Angle);
  json += ",\"buzzer\":";
  json += buzzerActive ? "true" : "false";
  json += ",\"notif\":" + String((int)notifStatus);
  json += ",\"queued\":" + String(queuedSamples());
  json += ",\"mode\":\"" + String(modeName()) + "\"}";
  server.send(200, "application/json", json);
}
// ================= TELEGRAM =================
String urlEncode(const String& text) {
  const char hex[] = "0123456789ABCDEF";
  String output;
  for (size_t i = 0; i < text.length(); i++) {
    unsigned char c = text[i];
    if ((c >= 'a' && c <= 'z') ||
        (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') ||
        c == '-' || c == '_' || c == '.' || c == '~') {
      output += char(c);
    } else {
      output += '%';
      output += hex[c >> 4];
      output += hex[c & 15];
    }
  }
  return output;
}
// true hanya jika Telegram membalas HTTP 200
bool kirimTelegram(const String& pesan) {
  if (WiFi.status() != WL_CONNECTED) return false;
  if (String(BOT_TOKEN) == "TOKEN_BARU_DARI_BOTFATHER") return false;
  if (httpsLock == nullptr ||
      xSemaphoreTake(httpsLock, pdMS_TO_TICKS(10000)) != pdTRUE) return false;
  bool ok = false;
  {
    WiFiClientSecure client;
    client.setInsecure(); // Prototipe: sertifikat tidak diverifikasi.
    HTTPClient http;
    http.setConnectTimeout(3000);
    http.setTimeout(3000);
    String url = "https://api.telegram.org/bot";
    url += BOT_TOKEN;
    url += "/sendMessage";
    if (http.begin(client, url)) {
      http.addHeader("Content-Type",
                     "application/x-www-form-urlencoded");
      int code = http.POST("chat_id=" + String(CHAT_ID) +
                           "&text=" + urlEncode(pesan));
      ok = (code == 200);
      http.end();
    }
  }
  xSemaphoreGive(httpsLock);
  return ok;
}
void telegramTask(void* parameter) {
  TelegramEvent event;
  for (;;) {
    if (xQueueReceive(telegramQueue, &event, portMAX_DELAY) == pdTRUE) {
      String pesan;
      if (event.startup) {
        pesan = "🟢 [SISTEM AKTIF]\n\n"
                "Smart Fire Detection siap beroperasi.\n\n"
                "📡 IP Web Monitor: http://" + WiFi.localIP().toString();
      } else if (event.fire) {
        pesan = "🚨🔥 [ALERT KEBAKARAN]\n\n"
                "Api terdeteksi!\n\n"
                "📊 Detail Sensor:\n"
                "• Posisi Api: " + String(event.angle) + "°\n"
                "• Pompa: Aktif\n\n"
                "⚠️ Mohon segera lakukan pengecekan!\n"
                "🕐 Waktu: " + String(event.detik) + " detik sejak boot";
      } else {
        pesan = "✅ [KONDISI AMAN]\n\n"
                "Api sudah tidak terdeteksi.\n\n"
                "📊 Detail Sensor:\n"
                "• Posisi Api Terakhir: " + String(event.angle) + "°\n"
                "• Pompa: Mati\n"
                "• Scanner: Kembali memindai\n\n"
                "🕐 Waktu: " + String(event.detik) + " detik sejak boot";
      }
      bool ok = kirimTelegram(pesan);
      // Hanya pesan api yang mengubah status; jangan timpa jika api sudah padam
      if (event.fire && notifStatus == NOTIF_PENDING) {
        notifStatus = ok ? NOTIF_SENT : NOTIF_FAILED;
      }
    }
  }
}
void requestNotification(bool fire, int angle) {
  if (telegramQueue == nullptr) {
    if (fire) notifStatus = NOTIF_FAILED;
    return;
  }
  // Jangan turunkan status SENT menjadi PENDING saat pesan ulang berkala
  if (fire && notifStatus != NOTIF_SENT) notifStatus = NOTIF_PENDING;
  TelegramEvent event = {fire, angle, false, millis() / 1000};
  if (xQueueSend(telegramQueue, &event, 0) != pdTRUE && fire &&
      notifStatus == NOTIF_PENDING) {
    notifStatus = NOTIF_FAILED;
  }
}
// ================= CLOUD =================
// Berjalan di task sendiri agar POST yang lambat tidak menunda loop pompa.
void cloudTask(void* parameter) {
  const bool configured = String(API_KEY) != "ISI_API_KEY_BACKEND";
  Sample batch[CLOUD_BATCH];
  const String url = String(BACKEND_URL) + "/api/data";
  for (;;) {
    if (!configured || WiFi.status() != WL_CONNECTED) {
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }
    int n = peekSamples(batch, CLOUD_BATCH);
    if (n == 0) {
      vTaskDelay(pdMS_TO_TICKS(500));
      continue;
    }
    // age_ms = berapa lama sampel itu lalu; server menghitung waktu aslinya,
    // jadi ESP32 tidak butuh jam/NTP.
    uint32_t nowMs = millis();
    String body = "{\"readings\":[";
    for (int i = 0; i < n; i++) {
      if (i) body += ',';
      body += "{\"fire\":" + String(batch[i].fire);
      body += ",\"angle\":" + String(batch[i].angle);
      body += ",\"pump\":" + String(batch[i].pump);
      body += ",\"buzzer\":" + String(batch[i].buzzer);
      body += ",\"notif\":" + String(batch[i].notif);
      body += ",\"age_ms\":" + String((uint32_t)(nowMs - batch[i].ms)) + "}";
    }
    body += "]}";
    int code = -1;
    if (xSemaphoreTake(httpsLock, pdMS_TO_TICKS(10000)) == pdTRUE) {
      {
        // https:// untuk server cloud, http:// untuk server lokal (run.bat)
        WiFiClientSecure secureClient;
        WiFiClient plainClient;
        secureClient.setInsecure(); // Prototipe: sertifikat tidak diverifikasi.
        HTTPClient http;
        http.setConnectTimeout(4000);
        http.setTimeout(4000);
        bool begun = url.startsWith("https://")
                       ? http.begin(secureClient, url)
                       : http.begin(plainClient, url);
        if (begun) {
          http.addHeader("Content-Type", "application/json");
          http.addHeader("x-api-key", API_KEY);
          code = http.POST(body);
          http.end();
        }
      }
      xSemaphoreGive(httpsLock);
    }
    if (code >= 200 && code < 300) {
      lastCloudOkAt = millis();
      int left = dropThrough(batch[n - 1].seq);
      // Masih ada antrean: lanjut cepat. Kosong: tunggu sampel berikutnya.
      vTaskDelay(pdMS_TO_TICKS(left > 0 ? 100 : 1000));
    } else if (code == 400) {
      // Ditolak server karena isinya tidak valid: buang agar antrean tidak macet
      Serial.println("Cloud menolak batch (400), dibuang.");
      dropThrough(batch[n - 1].seq);
      vTaskDelay(pdMS_TO_TICKS(1000));
    } else {
      // Offline / server error / API key salah: simpan, coba lagi nanti
      vTaskDelay(pdMS_TO_TICKS(3000));
    }
  }
}
// ================= POMPA =================
// Driver relay: hanya mengubah pin jika kondisinya berubah
void relayWrite(bool on) {
  static int8_t current = -1;          // -1 = belum diinisialisasi
  int8_t target = on ? 1 : 0;
  if (current == target) return;
  current = target;
  if (on) {
    digitalWrite(RELAY_PIN, RELAY_ON_LEVEL);
    pinMode(RELAY_PIN, OUTPUT);
    digitalWrite(RELAY_PIN, RELAY_ON_LEVEL);
  } else if (RELAY_ACTIVE_LOW) {
    pinMode(RELAY_PIN, INPUT);          // lepas pin: relay aktif LOW pasti OFF
  } else {
    digitalWrite(RELAY_PIN, RELAY_OFF_LEVEL);
    pinMode(RELAY_PIN, OUTPUT);
    digitalWrite(RELAY_PIN, RELAY_OFF_LEVEL);
  }
}
void pumpOff() {
  relayWrite(false);
  pumpRunning = false;
}
// Syarat lengkap pompa boleh nyala
bool pumpAllowed(unsigned long now) {
  return state == SPRAYING &&
         fireDetected && rawFire &&          // api masih terlihat
         !scannerMoving() &&                 // servo flame diam
         servo1AtTarget &&                   // servo pompa sudah di sudut api
         servo1Angle == fireAngle &&
         (now - servo1ReachedAt) >= SPRAY_DELAY_MS;  // servo pompa sudah stabil
}
// SATU-SATUNYA fungsi yang boleh menyalakan pompa
void updatePump(unsigned long now) {
  if (pumpAllowed(now)) {
    relayWrite(true);
    pumpRunning = true;
  } else {
    pumpOff();
  }
}
// ================= SENSOR DAN SERVO =================
void updateFlame(unsigned long now) {
  flameRaw = digitalRead(FLAME_PIN);
  flameAnalog = analogRead(FLAME_A_PIN);   // hanya untuk monitoring
  rawFire = (flameRaw == FLAME_ACTIVE_LEVEL);
  if (rawFire != previousRawFire) {
    previousRawFire = rawFire;
    rawChangedAt = now;
  }
  unsigned long elapsed = now - rawChangedAt;
  if (rawFire && elapsed >= FIRE_CONFIRM_MS) {
    fireDetected = true;
  } else if (!rawFire && elapsed >= FIRE_CLEAR_MS) {
    fireDetected = false;
  }
}
void writeServo1(int angle) {
  pumpOff();                 // pompa OFF setiap servo pompa bergerak
  servo1Angle = angle;
  servo1.write(servo1Angle);
  servo1AtTarget = false;
}
void sweepServoFlame(unsigned long now) {
  if (!scannerMoving()) return;
  pumpOff();                 // pompa OFF selama scanner menyapu
  if (now - lastServoUpdate < SERVO_INTERVAL_MS) return;
  lastServoUpdate = now;
  servo2Angle += servo2Dir;
  if (servo2Angle >= 180) {
    servo2Angle = 180;
    servo2Dir = -1;
  } else if (servo2Angle <= 0) {
    servo2Angle = 0;
    servo2Dir = 1;
  }
  servo2.write(servo2Angle);
}
void updateBuzzer(unsigned long now) {
  static bool previousOn = false;
  unsigned long phase = now % 1000;
  buzzerActive = fireDetected && rawFire;   // alarm aktif selama api terlihat
  bool on = buzzerActive &&
            (phase < 80 || (phase >= 200 && phase < 280));
  if (on != previousOn) {
    if (on) tone(BUZZER_PIN, 800);
    else noTone(BUZZER_PIN);
    previousOn = on;
  }
}
void returnToScanning() {
  pumpOff();                 // matikan pompa SEBELUM servo bergerak
  state = SCANNING;
  writeServo1(SERVO1_HOME);
  requestNotification(false, fireAngle);
  notifStatus = NOTIF_NONE;  // kejadian api selesai
}
// ================= SETUP =================
void setup() {
  // Relay dimatikan paling awal, sebelum apa pun
  pumpOff();
  Serial.begin(115200);
  pinMode(FLAME_PIN, INPUT);           // KY-026 sudah punya pull-up sendiri
  pinMode(FLAME_A_PIN, INPUT);
  analogReadResolution(12);            // A0: 0-4095
  pinMode(BUZZER_PIN, OUTPUT);
  noTone(BUZZER_PIN);
  // Alokasikan timer PWM untuk servo agar tidak bentrok dengan tone()
  ESP32PWM::allocateTimer(0);
  ESP32PWM::allocateTimer(1);
  servo1.setPeriodHertz(50);
  servo2.setPeriodHertz(50);
  servo1.attach(SERVO1_PIN, 500, 2400);
  servo2.attach(SERVO2_PIN, 500, 2400);
  servo1.write(SERVO1_HOME);
  servo2.write(servo2Angle);
  flameRaw = digitalRead(FLAME_PIN);
  rawFire = (flameRaw == FLAME_ACTIVE_LEVEL);
  previousRawFire = rawFire;
  rawChangedAt = millis();
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  lastWiFiRetry = millis();
  server.on("/", handleRoot);
  server.on("/data", handleData);
  server.begin();
  httpsLock = xSemaphoreCreateMutex();
  telegramQueue = xQueueCreate(8, sizeof(TelegramEvent));
  if (httpsLock != nullptr) {
    if (telegramQueue != nullptr) {
      if (xTaskCreatePinnedToCore(
            telegramTask, "telegram", 12288,   // stack lebih besar untuk HTTPS
            nullptr, 1, nullptr, 0) != pdPASS) {
        vQueueDelete(telegramQueue);
        telegramQueue = nullptr;
        Serial.println("Task Telegram gagal dibuat.");
      }
    }
    if (xTaskCreatePinnedToCore(
          cloudTask, "cloud", 12288,
          nullptr, 1, nullptr, 0) != pdPASS) {
      Serial.println("Task Cloud gagal dibuat.");
    }
  } else {
    Serial.println("Mutex HTTPS gagal dibuat; Telegram & Cloud nonaktif.");
    if (telegramQueue != nullptr) vQueueDelete(telegramQueue);
    telegramQueue = nullptr;
  }
  if (String(API_KEY) == "ISI_API_KEY_BACKEND") {
    Serial.println("API_KEY belum diisi: data tidak dikirim ke cloud.");
  }
  Serial.printf("Relay aktif %s di GPIO%d | Flame aktif %s di GPIO%d\n",
                RELAY_ACTIVE_LOW ? "LOW" : "HIGH", RELAY_PIN,
                FLAME_ACTIVE_LEVEL == HIGH ? "HIGH" : "LOW", FLAME_PIN);
  Serial.println("Pompa hanya ON saat api terdeteksi & servo pompa diam di sudut api.");
}
// ================= LOOP =================
void loop() {
  unsigned long now = millis();
  updateFlame(now);
  bool fireNow = fireDetected && rawFire;
  // Api tidak terlihat -> pompa langsung OFF
  if (!fireNow) {
    pumpOff();
  }
  // Api hilang selama FIRE_CLEAR_MS -> kembali memindai
  if (!fireDetected && state != SCANNING) {
    returnToScanning();
  }
  switch (state) {
    case SCANNING:
      pumpOff();
      if (fireNow) {
        // Scanner berhenti di sudut api
        fireAngle = servo2Angle;
        servo2.write(fireAngle);
        aimStartAngle = servo1Angle;
        servo1AtTarget = false;
        state = AIMING;
        stateStart = now;
        lastTelegramAt = now;
        notifStatus = NOTIF_NONE;        // kejadian api baru
        requestNotification(true, fireAngle);
      } else {
        sweepServoFlame(now);
      }
      break;
    case AIMING: {
      pumpOff();
      unsigned long elapsed = now - stateStart;
      if (elapsed >= AIM_TIME_MS) {
        // Posisi akhir: servo pompa tepat di sudut api
        writeServo1(fireAngle);
        servo1AtTarget = true;
        servo1ReachedAt = now;
        state = WAIT_SPRAY;
        stateStart = now;
      } else {
        int angle = aimStartAngle +
          (long)(fireAngle - aimStartAngle) *
          (long)elapsed / (long)AIM_TIME_MS;
        if (angle != servo1Angle) {
          writeServo1(angle);
        }
      }
      break;
    }
    case WAIT_SPRAY:
      pumpOff();
      // Kedua servo diam, tunggu servo pompa stabil
      if (fireNow && servo1AtTarget &&
          now - servo1ReachedAt >= SPRAY_DELAY_MS) {
        state = SPRAYING;
        stateStart = now;
      }
      break;
    case SPRAYING:
      // Kedua servo menahan sudut; pompa diatur oleh updatePump()
      break;
  }
  // Satu-satunya titik yang bisa menyalakan relay
  updatePump(now);
  if (state != SCANNING && fireNow) {
    bool retry = notifStatus == NOTIF_FAILED &&
                 now - lastTelegramAt >= TELEGRAM_RETRY_MS;
    if (retry || now - lastTelegramAt >= TELEGRAM_COOLDOWN_MS) {
      lastTelegramAt = now;
      requestNotification(true, fireAngle);
    }
  }
  updateBuzzer(now);
  recordSample(now);
  server.handleClient();
  if (WiFi.status() == WL_CONNECTED) {
    if (!ipPrinted) {
      Serial.print("Dashboard: http://");
      Serial.println(WiFi.localIP());
      ipPrinted = true;
      // Pesan "sistem aktif" dikirim sekali setiap boot
      static bool startupQueued = false;
      if (!startupQueued && telegramQueue != nullptr) {
        TelegramEvent event = {false, 0, true, millis() / 1000};
        startupQueued = xQueueSend(telegramQueue, &event, 0) == pdTRUE;
      }
    }
  } else {
    ipPrinted = false;
    if (now - lastWiFiRetry >= WIFI_RETRY_MS) {
      lastWiFiRetry = now;
      WiFi.reconnect();
    }
  }
  if (now - lastDebugAt >= 1000) {
    lastDebugAt = now;
    Serial.printf(
      "DO=%d | A0=%d | Api=%d | Pompa=%d | Relay=%d | Scan=%d | Flame=%d | ServoPompa=%d | Siap=%d | Buzzer=%d | Notif=%d | Antre=%d | Cloud=%d | %s\n",
      flameRaw, flameAnalog, fireDetected, pumpRunning,
      pumpRunning ? RELAY_ON_LEVEL : RELAY_OFF_LEVEL,
      scannerMoving(), servo2Angle, servo1Angle,
      servo1AtTarget, buzzerActive, (int)notifStatus,
      queuedSamples(), cloudRecentlyOk(now), modeName());
  }
  delay(1);
}
