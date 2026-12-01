// Points the ESP32 firmware at this computer: writes BACKEND_URL (LAN IP) and
// API_KEY (from SoftDev/backend/.env) into KODE_FINAL_CLOUD.ino under IS/.
// Called by run.bat. Pick the address yourself with:  set LOCAL_IP=192.168.x.x
'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');

const ROOT = path.join(__dirname, '..');
const ENV_FILE = path.join(ROOT, 'SoftDev', 'backend', '.env');
// The Arduino IDE requires a sketch to sit in a folder of the same name and
// offers to move it there, so the firmware may be in either place.
const INO_FILES = [
  path.join(ROOT, 'IS', 'KODE_FINAL_CLOUD.ino'),
  path.join(ROOT, 'IS', 'KODE_FINAL_CLOUD', 'KODE_FINAL_CLOUD.ino')
];

const PRIVATE_IP = /^(10\.|192\.168\.|172\.(1[6-9]|2\d|3[01])\.)/;
const VIRTUAL_NIC = /vethernet|virtual|vmware|vbox|wsl|hyper-v|docker|vpn|tailscale|zerotier|loopback|bluetooth|^utun|^bridge/i;
const WIFI_NIC = /wi-?fi|wlan|wireless|^en0$/i;
// Windows Mobile Hotspot always gives the host this address. Matched by address
// because the adapter name ("Local Area Connection* N") says nothing.
const HOTSPOT_HOST_IP = '192.168.137.1';

function parseEnv(text) {
  const env = {};
  for (const line of text.split(/\r?\n/)) {
    const match = line.match(/^\s*([A-Z_]+)\s*=\s*(.*?)\s*$/);
    if (match) env[match[1]] = match[2].replace(/^(["'])(.*)\1$/, '$2');
  }
  return env;
}

// Private IPv4 addresses of real network adapters: this PC's hotspot first (the
// ESP32 is on it when it is switched on), then Wi-Fi, then the rest.
function lanAddresses(interfaces) {
  const found = [];
  for (const [name, entries] of Object.entries(interfaces)) {
    if (VIRTUAL_NIC.test(name)) continue;
    for (const { family, internal, address } of entries || []) {
      if (family === 'IPv4' && !internal && PRIVATE_IP.test(address)) {
        found.push({ name, address });
      }
    }
  }
  const rank = ({ name, address }) =>
    address === HOTSPOT_HOST_IP ? 2 : Number(WIFI_NIC.test(name));
  return found.sort((a, b) => rank(b) - rank(a));
}

function setDefine(source, name, value) {
  const pattern = new RegExp(`^(#define[ \\t]+${name}[ \\t]+)"[^"\\r\\n]*"`, 'm');
  if (!pattern.test(source)) throw new Error(`#define ${name} not found in firmware`);
  return source.replace(pattern, (_, prefix) => `${prefix}"${value}"`);
}

function main() {
  const env = parseEnv(fs.readFileSync(ENV_FILE, 'utf8'));
  const port = env.PORT || '3000';
  const apiKey = env.API_KEY;
  if (!apiKey || /["\\]/.test(apiKey)) {
    throw new Error('API_KEY in SoftDev/backend/.env is missing or contains " or \\');
  }

  const candidates = lanAddresses(os.networkInterfaces());
  const ip = process.env.LOCAL_IP || (candidates[0] && candidates[0].address);
  if (!ip || !/^(\d{1,3}\.){3}\d{1,3}$/.test(ip)) {
    throw new Error('No usable LAN IP found. Connect to Wi-Fi or set LOCAL_IP.');
  }

  const url = `http://${ip}:${port}`;
  const sketches = INO_FILES.filter((file) => fs.existsSync(file));
  if (!sketches.length) {
    throw new Error('KODE_FINAL_CLOUD.ino not found in IS or IS\\KODE_FINAL_CLOUD');
  }
  let changed = false;
  for (const file of sketches) {
    const before = fs.readFileSync(file, 'utf8');
    const after = setDefine(setDefine(before, 'BACKEND_URL', url), 'API_KEY', apiKey);
    if (after !== before) {
      fs.writeFileSync(file, after);
      changed = true;
    }
  }

  for (const file of sketches) console.log(`       Sketch: ${file}`);
  console.log(`       Firmware BACKEND_URL = ${url}`);
  console.log('       Firmware API_KEY     = same as SoftDev/backend/.env');
  if (!process.env.LOCAL_IP && candidates.length > 1) {
    console.log('       Other addresses found (set LOCAL_IP to override):');
    for (const c of candidates.slice(1)) console.log(`         ${c.address}  ${c.name}`);
  }
  console.log(changed
    ? '       [ACTION] Firmware changed - UPLOAD it to the ESP32 with Arduino IDE.'
    : '       Firmware unchanged since last run.');
  console.log(`       Phone dashboard (same Wi-Fi): ${url}`);
  console.log('       Do NOT commit KODE_FINAL_CLOUD.ino with these values.');
}

if (require.main === module) {
  try {
    main();
  } catch (err) {
    console.error(`[WARNING] Firmware was not updated: ${err.message}`);
    process.exit(1);
  }
}

module.exports = { parseEnv, lanAddresses, setDefine };
