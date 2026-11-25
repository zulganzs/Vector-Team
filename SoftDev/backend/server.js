require('dotenv').config();
const express = require('express');
const cors = require('cors');
const path = require('path');
const fs = require('fs');
const Database = require('better-sqlite3');

const app = express();
const PORT = process.env.PORT || 3000;

// Middleware
app.use(cors());
app.use(express.json());

// ============================================================
// SQLITE DATABASE — persistent storage for sensor readings
// ============================================================
const DB_PATH = process.env.DB_PATH || path.join(__dirname, 'database.db');
const db = new Database(DB_PATH);

// Pragmas for safety + performance
db.pragma('journal_mode = WAL');
db.pragma('foreign_keys = ON');

// Schema (idempotent: safe to run on every boot)
db.exec(`
  CREATE TABLE IF NOT EXISTS sensor_readings (
    id         INTEGER PRIMARY KEY AUTOINCREMENT,
    ppm        REAL    NOT NULL DEFAULT 0,
    adc        INTEGER NOT NULL DEFAULT 0,
    flame      INTEGER NOT NULL DEFAULT 1,
    dist       REAL    NOT NULL DEFAULT 0,
    water_pct  REAL    NOT NULL DEFAULT 0,
    pump       INTEGER NOT NULL DEFAULT 0,
    timestamp  TEXT    NOT NULL
  );

  CREATE INDEX IF NOT EXISTS idx_sensor_readings_ts
    ON sensor_readings (timestamp DESC);

  CREATE TABLE IF NOT EXISTS connection_logs (
    id        INTEGER PRIMARY KEY AUTOINCREMENT,
    status    TEXT    NOT NULL,
    timestamp TEXT    NOT NULL
  );

  CREATE INDEX IF NOT EXISTS idx_connection_logs_ts
    ON connection_logs (timestamp DESC);
`);

// Columns added when the firmware started reporting fire angle, buzzer and
// notification status. Older databases are upgraded in place on boot.
// (ppm/adc/dist/water_pct stay in the table so existing rows are untouched,
// but the API no longer reads or writes them.)
const NEW_COLUMNS = {
  fire_angle:  'INTEGER',                      // scanner angle at fire, NULL when no fire
  buzzer:      'INTEGER NOT NULL DEFAULT 0',
  notif:       'INTEGER NOT NULL DEFAULT 0',   // 0 none, 1 sending, 2 sent, 3 failed
  backfilled:  'INTEGER NOT NULL DEFAULT 0',   // 1 = buffered offline, delivered late
  received_at: 'TEXT'                          // when the server received it
};
const existingColumns = new Set(
  db.prepare('PRAGMA table_info(sensor_readings)').all().map(c => c.name)
);
for (const [name, definition] of Object.entries(NEW_COLUMNS)) {
  if (!existingColumns.has(name)) {
    db.exec(`ALTER TABLE sensor_readings ADD COLUMN ${name} ${definition}`);
  }
}

// ============================================================
// CONFIG / CONSTANTS
// ============================================================

// ESP CONNECTION STATUS — ESP32 posts every 2s; if no data
// arrives within ESP_STALE_MS, we consider it disconnected.
const ESP_STALE_MS = 10000;

// History returned by /api/history (default / hard cap per request)
const DEFAULT_HISTORY = 100;
const MAX_HISTORY = 500;

// Persistence cap — keep only the newest readings on disk
const MAX_STORED_READINGS = 20000;

// One POST may carry a batch (the ESP32 flushes its offline buffer this way)
const MAX_BATCH = 100;
const MAX_AGE_MS = 7 * 24 * 60 * 60 * 1000;
// A reading older than this when it arrives was buffered while offline
const BACKFILL_AFTER_MS = 5000;

// Default "no data yet" response shape
const DEFAULT_LATEST = Object.freeze({
  flame: 0,
  fire_angle: null,
  pump: 0,
  buzzer: 0,
  notif: 0,
  backfilled: 0,
  timestamp: null,
  received_at: null
});

// ============================================================
// PREPARED STATEMENTS (compiled once, reused)
// ============================================================

const READING_COLUMNS =
  'flame, fire_angle, pump, buzzer, notif, backfilled, timestamp, received_at';

const stmtInsertReading = db.prepare(`
  INSERT INTO sensor_readings
    (flame, fire_angle, pump, buzzer, notif, backfilled, timestamp, received_at)
  VALUES
    (@flame, @fire_angle, @pump, @buzzer, @notif, @backfilled, @timestamp, @received_at)
`);

const stmtLatestReading = db.prepare(`
  SELECT ${READING_COLUMNS}
  FROM sensor_readings
  ORDER BY id DESC
  LIMIT 1
`);

const stmtHistory = db.prepare(`
  SELECT ${READING_COLUMNS}
  FROM sensor_readings
  ORDER BY id DESC
  LIMIT ?
`);

const stmtCountReadings = db.prepare(`
  SELECT COUNT(*) AS n FROM sensor_readings
`);

const stmtPruneReadings = db.prepare(`
  DELETE FROM sensor_readings
  WHERE id IN (
    SELECT id FROM sensor_readings
    ORDER BY id DESC
    LIMIT -1 OFFSET ?
  )
`);

const stmtInsertConnectionLog = db.prepare(`
  INSERT INTO connection_logs (status, timestamp)
  VALUES (?, ?)
`);

// ============================================================
// DB HELPERS
// ============================================================

function readLatestData() {
  return stmtLatestReading.get() || { ...DEFAULT_LATEST };
}

// Oldest-first, so the dashboard can slice the tail for "newest N".
function readHistory(limit = DEFAULT_HISTORY) {
  return stmtHistory.all(limit).reverse();
}

function pruneOldReadingsIfNeeded() {
  const { n } = stmtCountReadings.get();
  if (n > MAX_STORED_READINGS) {
    // Keep the newest MAX_STORED_READINGS rows; delete the rest.
    const removed = db.transaction(() => {
      const info = stmtPruneReadings.run(MAX_STORED_READINGS);
      return info.changes;
    })();
    if (removed > 0) {
      console.log(`[KODE Backend] Pruned ${removed} old sensor readings (kept last ${MAX_STORED_READINGS})`);
    }
  }
}

// ============================================================
// ESP CONNECTION CHECK — uses latest reading timestamp from DB
// ============================================================

// Judged on when the server last heard from the device (received_at), not on
// the reading's own time: a flushed offline backlog carries old timestamps
// but proves the device is alive right now.
function isEspConnected(latest) {
  const seen = latest && (latest.received_at || latest.timestamp);
  if (!seen) return false;
  const t = new Date(seen).getTime();
  if (Number.isNaN(t)) return false;
  return (Date.now() - t) < ESP_STALE_MS;
}

// ============================================================
// API KEY AUTH — the ESP32 must send this header
// ============================================================
const API_KEY = process.env.API_KEY || 'KODE_IOT_SECRET_KEY_2024';

function authenticate(req, res, next) {
  const key = req.headers['x-api-key'];
  if (!key || key !== API_KEY) {
    return res.status(401).json({ error: 'Unauthorized — invalid or missing API key' });
  }
  next();
}

// ============================================================
// ROUTES
// ============================================================

// Turn one raw JSON item from the ESP32 into a DB row, or null if invalid.
// `age_ms` is how long ago the ESP32 took the sample; the server derives the
// real timestamp from it, so the device needs no synchronised clock.
function parseReading(item, receivedAtMs) {
  if (!item || typeof item !== 'object') return null;

  const fireRaw = item.fire !== undefined ? item.fire : item.flame;
  if (fireRaw === undefined) return null;

  const flag = (v) => (Number(v) ? 1 : 0);
  const fire = flag(fireRaw);

  const angle = Number(item.angle);
  const fireAngle = fire && Number.isFinite(angle) && angle >= 0 && angle <= 180
    ? Math.round(angle)
    : null;

  const notif = Math.min(3, Math.max(0, parseInt(item.notif, 10) || 0));

  let ageMs = Number(item.age_ms);
  if (!Number.isFinite(ageMs) || ageMs < 0) ageMs = 0;
  ageMs = Math.min(ageMs, MAX_AGE_MS);

  return {
    flame: fire,
    fire_angle: fireAngle,
    pump: flag(item.pump),
    buzzer: flag(item.buzzer),
    notif: fire ? notif : 0,
    backfilled: ageMs > BACKFILL_AFTER_MS ? 1 : 0,
    timestamp: new Date(receivedAtMs - ageMs).toISOString(),
    received_at: new Date(receivedAtMs).toISOString(),
    _age: ageMs
  };
}

// ESP32 POSTs sensor data here: a single object, or {"readings": [...]}
// when it is flushing readings buffered while offline.
app.post('/api/data', authenticate, (req, res) => {
  const body = req.body;
  const items = Array.isArray(body && body.readings) ? body.readings : [body];

  if (items.length === 0 || items.length > MAX_BATCH) {
    return res.status(400).json({ error: `Batch must hold 1-${MAX_BATCH} readings` });
  }

  const receivedAtMs = Date.now();
  const readings = [];
  for (const item of items) {
    const reading = parseReading(item, receivedAtMs);
    if (!reading) {
      return res.status(400).json({ error: 'Each reading needs a "fire" field' });
    }
    readings.push(reading);
  }

  // Oldest first, so the newest reading is the last row inserted.
  readings.sort((a, b) => b._age - a._age);

  db.transaction(() => {
    for (const { _age, ...row } of readings) stmtInsertReading.run(row);
    stmtInsertConnectionLog.run('online', new Date(receivedAtMs).toISOString());
  })();

  pruneOldReadingsIfNeeded();

  const last = readings[readings.length - 1];
  const late = readings.filter(r => r.backfilled).length;
  console.log(
    `[${last.received_at}] +${readings.length} reading(s) (${late} backfilled) ` +
    `Fire=${last.flame} Angle=${last.fire_angle} Pump=${last.pump} ` +
    `Buzzer=${last.buzzer} Notif=${last.notif}`
  );

  res.json({ status: 'ok', stored: readings.length });
});

// Frontend GETs current data (public — no auth needed for dashboard)
app.get('/api/data', (req, res) => {
  const latest = readLatestData();
  res.json({ ...latest, esp_connected: isEspConnected(latest) });
});

// Get data history (oldest-first, up to ?limit=)
app.get('/api/history', (req, res) => {
  const requested = parseInt(req.query.limit, 10);
  const limit = Number.isFinite(requested)
    ? Math.min(MAX_HISTORY, Math.max(1, requested))
    : DEFAULT_HISTORY;
  res.json(readHistory(limit));
});

// ESP connection status — frontend polls this to check if ESP32 is alive
app.get('/api/status', (req, res) => {
  const latest = readLatestData();
  res.json({
    esp_connected: isEspConnected(latest),
    last_seen: latest.received_at || latest.timestamp,
    stale_threshold_ms: ESP_STALE_MS,
    uptime: process.uptime()
  });
});

// Health check
app.get('/api/health', (req, res) => {
  const latest = readLatestData();
  const { n: readingsStored } = stmtCountReadings.get();
  res.json({
    status: 'online',
    uptime: process.uptime(),
    lastUpdate: latest.received_at || latest.timestamp,
    readingsStored
  });
});

// Serve the frontend dashboard from this server when the folder is present.
// Local runs (run.bat) get backend + frontend on one port, http://localhost:3000.
// API-only deploys (Railway) do not include ../frontend and are unaffected.
const FRONTEND_DIR = path.join(__dirname, '..', 'frontend');
if (fs.existsSync(FRONTEND_DIR)) app.use(express.static(FRONTEND_DIR));

// Root — simple status page
app.get('/', (req, res) => {
  res.json({
    name: 'KODE IoT Monitoring Backend',
    version: '1.2.0',
    storage: 'sqlite',
    endpoints: {
      'POST /api/data': 'ESP32 sends one reading or {readings:[...]} (requires x-api-key header)',
      'GET  /api/data': 'Get latest sensor data (public)',
      'GET  /api/status': 'ESP connection status (public)',
      'GET  /api/history': 'Get recent readings, ?limit=1-500, default 100 (public)',
      'GET  /api/health': 'Health check'
    }
  });
});

// ============================================================
// GRACEFUL SHUTDOWN — close DB cleanly on signals / exceptions
// ============================================================
function shutdown(reason) {
  console.log(`[KODE Backend] Shutting down (${reason})...`);
  try { db.close(); } catch (_) { /* ignore */ }
  process.exit(0);
}
process.on('SIGINT',  () => shutdown('SIGINT'));
process.on('SIGTERM', () => shutdown('SIGTERM'));
process.on('uncaughtException', (err) => {
  console.error('[KODE Backend] Uncaught exception:', err);
  shutdown('uncaughtException');
});

// Start server
app.listen(PORT, () => {
  const { n } = stmtCountReadings.get();
  console.log(`[KODE Backend] Server running on port ${PORT}`);
  console.log(`[KODE Backend] SQLite DB: ${DB_PATH}`);
  console.log(`[KODE Backend] Stored readings on boot: ${n}`);
  console.log(`[KODE Backend] API Key: ${API_KEY.substring(0, 4)}...`);
  console.log(`[KODE Backend] Endpoints:`);
  console.log(`   POST /api/data   — ESP32 sends data`);
  console.log(`   GET  /api/data   — Dashboard reads data`);
  console.log(`   GET  /api/status — ESP connection status`);
  console.log(`   GET  /api/health — Health check`);
});
