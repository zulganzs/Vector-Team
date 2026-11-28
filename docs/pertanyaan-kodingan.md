# Latihan Presentasi: Pertanyaan Seputar Kodingan

Buka baris yang dirujuk, lalu latih menjelaskannya dengan kata-kata sendiri.

## Firmware ([KODE_FINAL_CLOUD.ino](../IS/KODE_FINAL_CLOUD.ino))

**1. Apa isi `setup()` dan `loop()`?** ([loop](../IS/KODE_FINAL_CLOUD.ino#L580))
`setup()` jalan sekali untuk menyiapkan pin, servo, WiFi dan task. `loop()` berulang untuk membaca sensor, menggerakkan servo dan mengatur pompa.

**2. Kenapa pakai `millis()`, bukan `delay()` panjang?**
Supaya tidak *blocking*: sensor, servo dan buzzer tetap diproses.

**3. Apa fungsi `enum State`?** ([baris 63](../IS/KODE_FINAL_CLOUD.ino#L63))
Membentuk *state machine*: `SCANNING`, `AIMING`, `WAIT_SPRAY`, `SPRAYING`.

**4. Jelaskan `updateFlame()`.** ([baris 464](../IS/KODE_FINAL_CLOUD.ino#L464))
Membaca sensor dan melakukan *debounce*: 100 ms untuk ada api, 200 ms untuk padam.

**5. Jelaskan `pumpAllowed()`.** ([baris 446](../IS/KODE_FINAL_CLOUD.ino#L446))
Semua syarat digabung dengan `&&`. Kalau satu tidak terpenuhi, pompa mati.

**6. Bagaimana servo menyapu?** ([baris 485](../IS/KODE_FINAL_CLOUD.ino#L485))
Sudut ditambah atau dikurangi 1° tiap 20 ms, arahnya dibalik di 0° dan 180°.

**7. Apa fungsi `xTaskCreatePinnedToCore`?**
Menjalankan `telegramTask` dan `cloudTask` sebagai task terpisah di core 0.

**8. Apa beda queue, mutex dan `portENTER_CRITICAL`?**
Queue mengirim kejadian ke task Telegram. Mutex `httpsLock` membatasi satu koneksi TLS pada satu waktu. *Critical section* melindungi buffer yang diakses dua task.

**9. Bagaimana buffer offline bekerja?** ([baris 110](../IS/KODE_FINAL_CLOUD.ino#L110))
*Ring buffer*: kalau penuh, data terlama dibuang. Data terkirim baru dihapus setelah `POST` sukses.

**10. Apa yang terjadi kalau `POST` gagal?** ([cloudTask](../IS/KODE_FINAL_CLOUD.ino#L361))
Kode 400 membuat batch dibuang. Pada kegagalan lain, data disimpan dan dicoba lagi 3 detik kemudian.

## Backend ([server.js](../SoftDev/backend/server.js))

**11. Apa itu middleware?** ([authenticate](../SoftDev/backend/server.js#L197))
Fungsi yang dijalankan sebelum handler, contohnya `cors()`, `express.json()` dan `authenticate`.

**12. Apa tugas `parseReading()`?** ([baris 212](../SoftDev/backend/server.js#L212))
Memvalidasi dan menormalkan input dari ESP32.

**13. Bagaimana mencegah SQL injection?**
Memakai *prepared statements* dengan parameter, bukan menyambung string.

**14. Kenapa pakai `db.transaction()`?** ([baris 268](../SoftDev/backend/server.js#L268))
Semua data dalam satu batch tersimpan atau batal bersama, dan lebih cepat.

**15. Apa arti kode 400 dan 401?**
400 berarti data tidak valid. 401 berarti API key salah atau tidak ada.

## Frontend

**16. Apa fungsi `async/await` dan `try/catch` di `poll()`?** ([app.js](../SoftDev/frontend/js/app.js#L29))
Menunggu respons tanpa membekukan halaman dan menangani kegagalan.

**17. Kenapa baru dianggap error setelah 3 kali gagal?** ([app.js](../SoftDev/frontend/js/app.js#L56))
Supaya gangguan sesaat tidak langsung ditampilkan sebagai terputus.

**18. Apa kelemahan `setInterval(poll, 2000)`?** ([app.js](../SoftDev/frontend/js/app.js#L152))
Kalau request lebih lama dari 2 detik, request bisa menumpuk. Solusinya memanggil `setTimeout` setelah request selesai.

**19. Kenapa kode dipecah jadi `api.js`, `state.js` dan `ui.js`?**
Memisahkan pengambilan data, penyimpanan state dan tampilan.

**20. Kenapa `setText()` mengecek teks dulu?** ([ui.js](../SoftDev/frontend/js/ui.js#L3))
Supaya DOM hanya diubah saat nilainya berubah, sehingga *screen reader* tidak membacanya berulang.

**21. Apakah `innerHTML` di tabel riwayat aman?** ([ui.js](../SoftDev/frontend/js/ui.js#L236))
Relatif aman karena server sudah mengubah nilai sensor menjadi angka. Kalau nanti ada teks bebas, harus di-*escape*.

**22. Apa strategi cache di service worker?** ([sw.js](../SoftDev/frontend/sw.js#L44))
*Network-first* untuk API Railway, *cache-first* untuk file statis.

## Kalau diminta ubah kode langsung

| Yang diubah | Konstanta | File |
|---|---|---|
| Batas ESP32 dianggap offline | `ESP_STALE_MS` | `server.js` |
| Interval refresh dashboard | `INTERVAL` | `app.js` |
| Kecepatan scan servo | `SERVO_INTERVAL_MS` | `KODE_FINAL_CLOUD.ino` |
| Jeda notifikasi Telegram | `TELEGRAM_COOLDOWN_MS` | `KODE_FINAL_CLOUD.ino` |
