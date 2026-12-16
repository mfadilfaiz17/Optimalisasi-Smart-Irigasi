const SKENARIO = {
    STANDBY:        { tanah: 52, air: 'Tersedia', pompa: 'MATI',  arus: 0.000, diagnosis: 'STANDBY',        uptime_ms: 12500 },
    NORMAL:         { tanah: 32, air: 'Tersedia', pompa: 'AKTIF', arus: 0.280, diagnosis: 'IRIGASI NORMAL', uptime_ms: 24750 },
    DRY_RUN_AIR:    { tanah: 28, air: 'Kosong',   pompa: 'MATI',  arus: 0.000, diagnosis: 'AIR HABIS', uptime_ms: 31000 },
    OVERCURRENT:    { tanah: 30, air: 'Tersedia', pompa: 'MATI',  arus: 0.520, diagnosis: 'OVERCURRENT',    uptime_ms: 42250 },
    DRY_RUN:        { tanah: 29, air: 'Tersedia', pompa: 'MATI',  arus: 0.040, diagnosis: 'DRY RUN',    uptime_ms: 53500 },
    DRY_RUN_TUNGGU: { tanah: 31, air: 'Tersedia', pompa: 'MATI',  arus: 0.000, diagnosis: 'DRY RUN TUNGGU', uptime_ms: 64000 }
};

// Rincian per kondisi: [penyebab, tindakan sistem, lanjutannya]
const KONDISI = {
    'INIT': ['Alat baru menyala.', 'Sensor sedang disiapkan.', 'Kontrol mulai setelah sekitar 5 detik.'],
    'STANDBY': ['Tanah belum perlu disiram.', 'Pompa mati, sistem memantau.', 'Pompa menyala jika tanah di bawah 40%.'],
    'IRIGASI AKTIF': ['Tanah kering dan air sungai tersedia.', 'Pompa baru dinyalakan.', 'Arus diperiksa setelah 2 detik.'],
    'IRIGASI NORMAL': ['Arus pompa dalam batas aman (0.145 - 0.45 A).', 'Air sungai dipompa ke sawah.', 'Pompa mati jika tanah di atas 60%.'],
    'TANAH CUKUP': ['Tanah sudah di atas 60%.', 'Pompa dimatikan.', 'Sistem kembali memantau.'],
    'DRY RUN TUNGGU': ['Arus pompa di bawah 0.145 A pada percobaan pertama.', 'Pompa dimatikan dan menunggu jeda 30 detik.', 'Sistem mencoba sekali lagi; jika gagal lagi pompa dikunci.'],
    'TANAH BASAH': ['Tanah di atas 60%.', 'Pompa tidak dijalankan.', 'Sistem terus memantau.'],
    'AIR HABIS': ['Air sungai tidak terdeteksi pelampung.', 'Pompa ditahan mati.', 'Normal kembali sekitar 5 detik setelah air tersedia.'],
    'OVERCURRENT': ['Arus pompa di atas 0.45 A.', 'Pompa diputus dan dikunci.', 'Periksa pompa. Kunci hanya lepas lewat tombol Reset Kunci di Dashboard atau reset serial r.'],
    'DRY RUN': ['Arus pompa di bawah 0.145 A (tanpa beban).', 'Pompa diputus dan dikunci.', 'Periksa pipa isap. Kunci lepas lewat Reset Kunci, tanah di atas 60%, atau air sempat kosong lalu terisi (kecuali mode Manual).']
};

const PENTING = ['IRIGASI AKTIF', 'TANAH CUKUP', 'AIR HABIS', 'OVERCURRENT', 'DRY RUN'];

// Deskripsi komponen: [judul, deskripsi, baris tambahan]
const INFO = {
    box: ['Box Sistem IoT', 'Terpasang di tiang tengah sawah. Berisi ESP32 (FreeRTOS dua core), relay pompa, sensor arus INA219 dan LCD 16x2. Melayani halaman web lewat WiFi.',
        d => {
            const k = KONDISI[d.diagnosis];
            return k ? [['Penyebab', k[0]], ['Tindakan', k[1]], ['Selanjutnya', k[2]]] : [];
        }],
    power: ['Sumber Listrik Rumah', 'Stop kontak listrik rumah (AC) tersambung ke adaptor 12V (DC), lalu kabel menuju box IoT di tiang.',
        () => [['Keamanan', 'Gunakan ELCB dan kotak kedap air. Sisi AC dipasang teknisi.']]],
    river: ['Sungai dan Pelampung Air', 'Sumber air pompa. Sensor pelampung di GPIO 27 memastikan air tersedia.',
        d => [['Air', d.air]]],
    pump: ['Pompa Air', 'Mengisap air sungai ke sawah, dikendalikan relay GPIO 26 (active-LOW).',
        d => [['Pompa', d.pompa], ['Arus', d.arus.toFixed(3) + ' A']]],
    sensor: ['Sensor Kelembapan Tanah', 'Tertancap di sawah, terbaca lewat GPIO 34.',
        d => [['Kelembapan', d.tanah + ' %']]],
    field: ['Petak Sawah', 'Warna tanah dan genangan mengikuti kelembapan terukur.',
        d => [['Keadaan', d.tanah < 40 ? 'Kering' : d.tanah > 60 ? 'Basah' : 'Cukup']]],
    phone: ['Notifikasi WhatsApp', 'Pesan dikirim lewat Fonnte saat status penting berubah.',
        () => [['Jeda', 'Minimal 15 detik antar pesan']]]
};

const $ = id => document.getElementById(id);
let mode = 'LIVE';
let dipilih = 'box';
let terakhir = null;
let timerPoll = null;
let sesi = 0;
let halamanLCD = 0;
let isiPanel = '';

function setKoneksi() {}

function tampilkanInfo() {
    const info = INFO[dipilih];
    const baris = terakhir ? info[2](terakhir) : [];
    const status = dipilih !== 'box' ? '' : terakhir ? terakhir.diagnosis : 'Menunggu data';
    const warna = $('infoPanel').dataset.warna || '';
    // Hindari menulis ulang panel jika isinya sama (pembaca layar tidak mengulang)
    const tanda = JSON.stringify([dipilih, status, baris, warna]);
    if (tanda === isiPanel) return;
    isiPanel = tanda;

    $('infoTitle').textContent = info[0];
    $('infoDesc').textContent = info[1];
    $('infoStatus').textContent = status;
    $('infoStatus').hidden = !status;
    $('infoRows').replaceChildren(...baris.map(([label, nilai]) => {
        const wadah = document.createElement('div');
        const dt = document.createElement('dt');
        const dd = document.createElement('dd');
        dt.textContent = label;
        dd.textContent = nilai;
        wadah.append(dt, dd);
        return wadah;
    }));
}

function renderLCD() {
    if (!terakhir) return;
    const d = terakhir;
    const singkat = { 'TANAH BASAH': 'BASAH', 'TANAH CUKUP': 'CUKUP', 'IRIGASI AKTIF': 'AKTIF', 'IRIGASI NORMAL': 'NORMAL',
        'AIR HABIS': 'AIR HABIS', 'OVERCURRENT': 'OVERCURR', 'DRY RUN': 'DRY-RUN', 'DRY RUN TUNGGU': 'DRY TUNGGU' };
    const hal1 = halamanLCD < 2;
    $('lcd1').textContent = hal1 ? 'Tanah : ' + d.tanah + '%' : 'Pompa : ' + d.pompa;
    $('lcd2').textContent = hal1 ? 'Air   : ' + d.air.toUpperCase() : d.arus.toFixed(2) + 'A ' + (singkat[d.diagnosis] || d.diagnosis);
}

function render(data) {
    const d = {
        tanah: Math.max(0, Math.min(100, Number(data.tanah) || 0)),
        air: data.air === 'Tersedia' ? 'Tersedia' : 'Kosong',
        pompa: data.pompa === 'AKTIF' ? 'AKTIF' : 'MATI',
        arus: Number(data.arus) || 0,
        diagnosis: String(data.diagnosis || 'STANDBY').toUpperCase(),
        uptime: Number(data.uptime_ms) || 0
    };
    terakhir = d;

    const nyala = d.pompa === 'AKTIF';
    const over = d.diagnosis === 'OVERCURRENT';
    const kosong = d.diagnosis === 'DRY RUN';
    const bahaya = over || kosong || d.diagnosis === 'AIR HABIS';
    const cukup = d.diagnosis === 'TANAH CUKUP' || d.diagnosis === 'TANAH BASAH';
    const led = bahaya ? 'led-red' : nyala ? 'led-green' : cukup ? 'led-blue' : 'led-yellow';

    const kelas = [d.tanah < 40 ? 'soil-dry' : d.tanah > 60 ? 'soil-wet' : 'soil-ok', led];
    if (nyala) kelas.push('pumping');
    if (d.air === 'Kosong') kelas.push('dry');
    if (bahaya) kelas.push('fault');
    if (over || kosong) kelas.push('fault-lock');
    if (over) kelas.push('fault-over');
    if (kosong) kelas.push('fault-empty');
    if (PENTING.includes(d.diagnosis)) kelas.push('notify');
    $('scene').setAttribute('class', kelas.join(' '));

    $('waText1').textContent = d.diagnosis;
    $('uptimeText').textContent = d.uptime + ' ms';
    $('infoPanel').dataset.warna = bahaya ? 'danger' : nyala ? 'ok' : cukup ? 'full' : '';

    renderLCD();
    tampilkanInfo();
}

async function ambilDataLive(idSesi) {
    if (idSesi !== sesi) return;
    const controller = new AbortController();
    const batas = setTimeout(() => controller.abort(), 1500);
    try {
        const res = await fetch('/data_sensor?t=' + Date.now(), { cache: 'no-store', signal: controller.signal });
        if (!res.ok) throw new Error('HTTP ' + res.status);
        const data = await res.json();
        if (idSesi !== sesi) return;
        setKoneksi('live', 'Live ESP32');
        render(data);
    } catch (e) {
        if (idSesi !== sesi) return;
        setKoneksi('', terakhir ? 'Offline (data terakhir)' : 'Offline');
        $('scene').classList.add('paused', 'offline');
    } finally {
        clearTimeout(batas);
        if (idSesi === sesi) timerPoll = setTimeout(() => ambilDataLive(idSesi), 1000);
    }
}

function pilihMode(baru) {
    mode = baru;
    sesi++;
    clearTimeout(timerPoll);
    document.querySelectorAll('.mode-btn').forEach(b => b.classList.toggle('active', b.dataset.mode === mode));
    if (mode === 'LIVE') {
        setKoneksi('', 'Menghubungkan...');
        $('scene').classList.add('paused', 'offline');
        ambilDataLive(sesi);
    } else {
        setKoneksi('sim', 'Simulasi');
        render(SKENARIO[mode]);
    }
}

function pilihObjek(el) {
    dipilih = el.dataset.info;
    document.querySelectorAll('.hot').forEach(h => h.classList.toggle('selected', h === el));
    tampilkanInfo();
}

function buatPadi() {
    let isi = '';
    [355, 400, 445, 520].forEach((y, baris) => {
        for (let x = 370 + (baris % 2) * 22; x < 960; x += 46) {
            if (x > 505 && x < 720 && y > 440) continue;
            if (x > 355 && x < 450 && y > 430 && y < 530) continue;
            const jeda = -((x + y) % 26) / 10;
            isi += "<g class='blade' style='animation-delay:" + jeda + "s'><path d='M" + x + ' ' + y + 'q-3-14-11-20M' + x + ' ' + y + 'v-28M' + x + ' ' + y +
                "q3-14 11-20'/><circle class='grain' cx='" + x + "' cy='" + (y - 29) + "' r='3'/></g>";
        }
    });
    $('rice').innerHTML = isi;
}

document.addEventListener('DOMContentLoaded', () => {
    buatPadi();
    $('modeGroup').addEventListener('click', e => {
        const tombol = e.target.closest('.mode-btn');
        if (tombol) pilihMode(tombol.dataset.mode);
    });
    document.querySelectorAll('.hot').forEach(el => {
        el.addEventListener('click', () => pilihObjek(el));
        el.addEventListener('keydown', e => {
            if (e.key === 'Enter' || e.key === ' ') {
                e.preventDefault();
                pilihObjek(el);
            }
        });
    });
    setInterval(() => {
        if ($('scene').classList.contains('paused')) return;
        halamanLCD = (halamanLCD + 1) % 4;
        renderLCD();
    }, 1000);
    tampilkanInfo();
    pilihMode('LIVE');
});
