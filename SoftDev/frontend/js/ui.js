// Only touch the DOM when the value changed, so screen readers announce real
// state changes instead of every 2-second poll.
function setText(el, text) {
    if (el.textContent !== text) el.textContent = text;
}

// A reading is a container with data-state (safe | warn | danger | stale);
// the stylesheet decides what each state looks like.
function setCard(prefix, { state, value, sub, badge }) {
    const card = document.getElementById(`c-${prefix}`);
    const val = document.getElementById(`v-${prefix}`);
    const subEl = document.getElementById(`s-${prefix}`);
    const badgeEl = document.getElementById(`b-${prefix}`);
    if (!card || !val || !subEl || !badgeEl) return;

    card.dataset.state = state;
    setText(val, value);
    setText(subEl, sub);
    setText(badgeEl, badge);
}

const TITLE = document.title;

function formatTime(timestamp) {
    return new Date(timestamp).toLocaleTimeString("id-ID");
}

export function updateConnectionUI(ok, msg) {
    const dot = document.getElementById("dot");
    const connText = document.getElementById("conn-text");

    if (dot) {
        dot.className = "conn-dot " + (ok ? "on" : "off");
    }
    if (connText) {
        setText(connText, msg || (ok ? "Terhubung — data masuk" : "Terputus"));
    }
}

export function updateLastTimeUI(timestamp) {
    const el = document.getElementById("last-time");
    if (!el) return;
    if (timestamp) {
        el.textContent = "Data terakhir " + formatTime(timestamp);
        el.hidden = false;
    } else {
        el.hidden = true;
    }
}

const hasAngle = (angle) => Number.isFinite(angle);

export function updateFlameUI(flame, angle) {
    if (flame === 0) {
        setCard("flame", {
            state: "safe",
            value: "Aman",
            sub: "Flame sensor",
            badge: "Tidak ada api terdeteksi",
        });
        document.title = TITLE;
    } else {
        setCard("flame", {
            state: "danger",
            value: "Ada api",
            sub: hasAngle(angle) ? `Sudut api ${angle}°` : "Flame sensor",
            badge: "Sensor mendeteksi api",
        });
        // Visible in a background tab too.
        document.title = "KEBAKARAN — " + TITLE;
    }
}

export function updatePumpUI(pump) {
    if (pump === 1) {
        setCard("pump", {
            state: "warn",
            value: "Aktif",
            sub: "Relay",
            badge: "Menyemprot",
        });
    } else {
        setCard("pump", {
            state: "safe",
            value: "Mati",
            sub: "Relay",
            badge: "Standby",
        });
    }
}

export function updateAngleUI(flame, angle) {
    if (flame === 0) {
        setCard("angle", {
            state: "safe",
            value: "—",
            sub: "Posisi scanner",
            badge: "Tidak ada api",
        });
    } else if (hasAngle(angle)) {
        setCard("angle", {
            state: "danger",
            value: `${angle}°`,
            sub: "Posisi scanner",
            badge: "Api terdeteksi di sudut ini",
        });
    } else {
        setCard("angle", {
            state: "danger",
            value: "—",
            sub: "Posisi scanner",
            badge: "Sudut belum tercatat",
        });
    }
}

export function updateBuzzerUI(flame, buzzer) {
    if (buzzer === 1) {
        setCard("buzzer", {
            state: "warn",
            value: "Bunyi",
            sub: "Alarm",
            badge: "Alarm menyala",
        });
    } else {
        setCard("buzzer", {
            state: "safe",
            value: "Mati",
            sub: "Alarm",
            badge: "Standby",
        });
    }
}

// Notification state from the firmware: 0 none, 1 sending, 2 sent, 3 failed.
// "Sent" means Telegram accepted the message; it cannot prove anyone read it.
export function updateNotifUI(flame, notif) {
    if (flame === 0) {
        setCard("notif", {
            state: "safe",
            value: "—",
            sub: "Telegram",
            badge: "Tidak ada api",
        });
    } else if (notif === 2) {
        setCard("notif", {
            state: "safe",
            value: "Terkirim",
            sub: "Telegram",
            badge: "Pesan diterima Telegram",
        });
    } else if (notif === 1) {
        setCard("notif", {
            state: "warn",
            value: "Mengirim…",
            sub: "Telegram",
            badge: "Sedang dikirim",
        });
    } else {
        setCard("notif", {
            state: "danger",
            value: "Belum terkirim",
            sub: "Telegram",
            badge: notif === 3 ? "Gagal, mencoba ulang" : "Menunggu pengiriman",
        });
    }
}

/**
 * The ESP32 is not sending. Never show its last reading as if it were live:
 * a stale "Aman" on a fire monitor is worse than no answer.
 * @param {string|undefined} timestamp - Time of the last reading, if any.
 */
export function updateStaleUI(timestamp) {
    const since = timestamp
        ? `Data terakhir ${formatTime(timestamp)}`
        : "Belum ada data masuk";
    document.title = TITLE;
    setCard("flame", {
        state: "stale",
        value: "Tidak ada data",
        sub: since,
        badge: "Sensor tidak terhubung",
    });
    for (const [prefix, label] of [
        ["angle", "Sudut api"],
        ["pump", "Pompa"],
        ["buzzer", "Buzzer"],
        ["notif", "Notifikasi"],
    ]) {
        setCard(prefix, {
            state: "stale",
            value: "—",
            sub: since,
            badge: `${label} tidak diketahui`,
        });
    }
}

const HISTORY_COLS = 6;
const NOTIF_LABEL = { 1: "Mengirim", 2: "Terkirim", 3: "Gagal" };

function setHistoryNote(message) {
    const histEl = document.getElementById("hist");
    if (!histEl) return;
    histEl.innerHTML = `<tr><td colspan="${HISTORY_COLS}" class="cell-note"></td></tr>`;
    histEl.querySelector("td").textContent = message;
}

function setHistorySummary(message) {
    const el = document.getElementById("hist-note");
    if (el) setText(el, message);
}

export function updateHistoryUI(history) {
    const histEl = document.getElementById("hist");
    if (!histEl) return;

    if (!history || !history.length) {
        setHistorySummary("Belum ada riwayat tersimpan.");
        setHistoryNote(
            "Belum ada data. Riwayat muncul setelah ESP32 mengirim pembacaan pertama."
        );
        return;
    }

    const rows = history.slice().reverse();
    const late = rows.filter((r) => r.backfilled).length;
    setHistorySummary(
        `${rows.length} pembacaan terakhir, terbaru di atas.` +
        (late
            ? ` ${late} di antaranya direkam saat ESP32 offline dan dikirim setelah tersambung kembali.`
            : "")
    );

    histEl.innerHTML = rows
        .map((r) => {
            const fire = r.flame !== 0;
            const tag = r.backfilled
                ? ' <span class="tag" title="Direkam saat ESP32 offline, dikirim setelah tersambung">offline</span>'
                : "";
            const flameCell = fire
                ? '<td class="cell-alert">Api</td>'
                : "<td>Aman</td>";
            const angleCell = fire && hasAngle(r.fire_angle)
                ? `<td>${r.fire_angle}°</td>`
                : "<td>—</td>";
            let notifCell = "<td>—</td>";
            if (fire) {
                const label = NOTIF_LABEL[r.notif] || "Belum";
                notifCell = r.notif === 2
                    ? `<td>${label}</td>`
                    : `<td class="cell-alert">${label}</td>`;
            }
            return `<tr><td>${formatTime(r.timestamp)}${tag}</td>${flameCell}${angleCell}` +
                `<td>${r.pump ? "Aktif" : "Standby"}</td>` +
                `<td>${r.buzzer ? "Bunyi" : "Mati"}</td>${notifCell}</tr>`;
        })
        .join("");
}

/**
 * Called when the history request fails. Keeps rows already on screen;
 * only fills the empty table with an explanation.
 */
export function updateHistoryErrorUI() {
    const histEl = document.getElementById("hist");
    if (!histEl) return;
    const hasRows = histEl.querySelector("td:not(.cell-note)");
    if (!hasRows) {
        setHistoryNote("Riwayat gagal dimuat. Mencoba lagi otomatis setiap 2 detik.");
    }
}

export function handlePwaInstallUI(deferredPrompt) {
    const btnInstall = document.getElementById("btn-install");
    if (btnInstall) btnInstall.hidden = !deferredPrompt;
}

export function hidePwaInstallBtn() {
    const btnInstall = document.getElementById("btn-install");
    if (btnInstall) btnInstall.hidden = true;
}
