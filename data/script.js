let dataLog = [["No", "Waktu", "Uptime (ms)", "Kelembapan Tanah (%)", "Status Air", "Arus Pompa (A)", "Status Pompa", "Diagnosis Sistem"]];
let sedangFetch = false;

const INTERVAL_UPDATE_MS = 1000;

async function ambilDataSensor() {
    if (sedangFetch) {
        setTimeout(ambilDataSensor, 200);
        return;
    }
    sedangFetch = true;

    const controller = new AbortController();
    const timeoutId = setTimeout(() => controller.abort(), 1500);

    try {
        const response = await fetch('/data_sensor?t=' + Date.now(), {
            cache: 'no-store',
            signal: controller.signal
        });
        clearTimeout(timeoutId);

        if (!response.ok) throw new Error('HTTP ' + response.status);
        const data = await response.json();
        perbaruiKontrol(data);

        const arusFormatted = Number(data.arus).toFixed(3);
        document.getElementById("val_tanah").innerText = data.tanah;
        document.getElementById("val_air").innerText = data.air;
        document.getElementById("val_arus").innerText = arusFormatted;
        document.getElementById("val_pompa").innerText = data.pompa;
        document.getElementById("val_diagnosis").innerText = data.diagnosis || "-";

        const sekarang = new Date();
        const waktuSekarang = sekarang.toLocaleTimeString('id-ID', { hour12: false }) + '.' + String(sekarang.getMilliseconds()).padStart(3, '0');
        const nomorUrut = dataLog.length;

        dataLog.push([
            nomorUrut,
            waktuSekarang,
            data.uptime_ms,
            data.tanah,
            data.air,
            arusFormatted,
            data.pompa,
            data.diagnosis || "-"
        ]);

        document.getElementById("logCount").innerText = nomorUrut + " data terekam";

        const tbody = document.getElementById("logBody");
        const row = tbody.insertRow(0);
        row.innerHTML = `<td>${waktuSekarang}</td><td>${data.uptime_ms}</td><td>${data.tanah}%</td><td>${data.air}</td><td>${arusFormatted} A</td><td><b>${data.pompa}</b></td><td>${data.diagnosis || "-"}</td>`;

        while (tbody.rows.length > 10) {
            tbody.deleteRow(tbody.rows.length - 1);
        }
    } catch (err) {
        console.warn("Menunggu respons ESP32:", err.message);
    } finally {
        clearTimeout(timeoutId);
        sedangFetch = false;
        setTimeout(ambilDataSensor, INTERVAL_UPDATE_MS);
    }
}

document.addEventListener("DOMContentLoaded", ambilDataSensor);

// ===== Kontrol sistem =====
let aksiTertunda = null;
let sedangKirim = false;
let timerStatus = null;
let statusKontrol = { mode: 'OTOMATIS', siram_detik: 0, terkunci: false, kunci_manual: false, percobaan_dry: 0, tunggu_detik: 0 };
let dataTerakhir = { diagnosis: 'STANDBY', tanah: 0, airAda: true };

function formatSisa(detik) {
    const m = Math.floor(detik / 60);
    const s = detik % 60;
    return String(m).padStart(2, '0') + ':' + String(s).padStart(2, '0');
}

function setText(id, teks) {
    const el = document.getElementById(id);
    if (el && el.textContent !== teks) el.textContent = teks;
}

function segarkanTampilanKontrol() {
    const d = statusKontrol;
    const diag = dataTerakhir.diagnosis;
    const isManual = d.mode === 'MANUAL';
    const terkunci = Boolean(d.terkunci) || diag === 'OVERCURRENT' || diag === 'DRY RUN';
    const siramJalan = d.siram_detik > 0;

    // Judul status: satu informasi saja
    const label = document.getElementById('kontrolStatus');
    let status = isManual ? 'Manual' : 'Otomatis';
    let kelas = '';
    if (terkunci) {
        status = 'Terkunci: ' + diag;
        kelas = 'danger';
    } else if (d.tunggu_detik > 0) {
        status = 'Dry run, coba lagi ' + formatSisa(d.tunggu_detik);
        kelas = 'warn';
    } else if (siramJalan) {
        status = 'Siram ' + formatSisa(d.siram_detik);
    }
    label.textContent = status;
    label.className = kelas;

    // Mode
    const btnAuto = document.getElementById('btnModeOtomatis');
    const btnManual = document.getElementById('btnModeManual');
    btnAuto.classList.toggle('aktif', !isManual);
    btnManual.classList.toggle('aktif', isManual);
    btnAuto.setAttribute('aria-pressed', String(!isManual));
    btnManual.setAttribute('aria-pressed', String(isManual));
    btnAuto.disabled = isManual && (siramJalan || (terkunci && d.kunci_manual));

    // Siram: hanya tampil di mode Manual, alasan nonaktif cukup satu baris
    const grupSiram = document.getElementById('grupSiram');
    grupSiram.hidden = !isManual;
    let alasan = '';
    if (terkunci) alasan = 'Pompa terkunci, gunakan Reset';
    else if (!dataTerakhir.airAda) alasan = 'Air kosong';
    else if (dataTerakhir.tanah > 60) alasan = 'Tanah sudah di atas 60%';
    else if (d.tunggu_detik > 0) alasan = 'Menunggu dry run selesai';
    const bisaSiram = alasan === '' && !siramJalan;
    ['btnSiram1', 'btnSiram3', 'btnSiram5'].forEach(id => {
        const b = document.getElementById(id);
        b.disabled = !bisaSiram;
        b.hidden = siramJalan;
    });
    document.getElementById('btnStop').hidden = !siramJalan;
    setText('infoSiram', siramJalan ? 'Berhenti otomatis saat timer habis atau tanah di atas 60%' : alasan);

    // Reset: hanya tampil saat terkunci
    const grupReset = document.getElementById('grupReset');
    grupReset.hidden = !terkunci;
    const btnReset = document.getElementById('btnReset');
    btnReset.disabled = !dataTerakhir.airAda;
    const coba = d.percobaan_dry > 0 ? ' (percobaan ' + d.percobaan_dry + 'x)' : '';
    setText('infoReset', dataTerakhir.airAda ? 'Setelah Reset kembali ke Otomatis' + coba : 'Isi air dulu, baru Reset');
}

function perbaruiKontrol(data) {
    dataTerakhir = {
        diagnosis: String(data.diagnosis || '').toUpperCase(),
        tanah: Number(data.tanah) || 0,
        airAda: data.air === 'Tersedia'
    };
    segarkanTampilanKontrol();
}

async function ambilStatusKontrol() {
    clearTimeout(timerStatus);
    try {
        const res = await fetch('/status_kontrol?t=' + Date.now(), { cache: 'no-store' });
        if (!res.ok) throw new Error('HTTP ' + res.status);
        const d = await res.json();
        statusKontrol = {
            mode: String(d.mode || 'OTOMATIS').toUpperCase(),
            siram_detik: Number(d.siram_detik) || 0,
            terkunci: Boolean(d.terkunci),
            kunci_manual: Boolean(d.kunci_manual),
            percobaan_dry: Number(d.percobaan_dry) || 0,
            tunggu_detik: Number(d.tunggu_detik) || 0
        };
        segarkanTampilanKontrol();
    } catch (e) {
        const label = document.getElementById('kontrolStatus');
        label.textContent = 'Offline';
        label.className = 'danger';
    } finally {
        timerStatus = setTimeout(ambilStatusKontrol, 1000);
    }
}

function bukaDialog(aksi, param) {
    let teks;
    if (aksi === 'reset') {
        teks = ['Reset Kunci', 'Melepas kunci dan kembali ke Otomatis. Pastikan masalah pompa sudah diperbaiki.'];
    } else if (aksi === 'mode' && param === 'manual') {
        teks = ['Mode Manual', 'Pompa hanya menyala lewat tombol Siram.'];
    } else if (aksi === 'mode' && param === 'otomatis') {
        teks = ['Mode Otomatis', 'Pompa menyala saat tanah di bawah 40% dan berhenti di atas 60%.'];
    } else if (aksi === 'siram') {
        teks = ['Siram ' + param + ' menit', 'Berhenti lebih awal jika tanah di atas 60%, air habis, atau proteksi aktif.'];
    } else {
        return;
    }
    aksiTertunda = { aksi: aksi, param: param };
    document.getElementById('dlgJudul').textContent = teks[0];
    document.getElementById('dlgIsi').textContent = teks[1];
    document.getElementById('dlgPesan').textContent = '';
    document.getElementById('pinKontrol').value = '';
    document.getElementById('dlgKontrol').showModal();
    document.getElementById('pinKontrol').focus();
}

async function kirimStop() {
    try {
        await fetch('/kontrol?aksi=stop', { method: 'POST', cache: 'no-store' });
    } catch (err) {
        console.warn('Stop gagal:', err.message);
    }
    ambilStatusKontrol();
}

async function kirimAksi(e) {
    e.preventDefault();
    if (!aksiTertunda || sedangKirim) return;
    const pesan = document.getElementById('dlgPesan');
    const pin = document.getElementById('pinKontrol').value;
    if (!pin) { pesan.textContent = 'Isi PIN dulu.'; return; }
    sedangKirim = true;
    try {
        let q = 'aksi=' + encodeURIComponent(aksiTertunda.aksi);
        if (aksiTertunda.aksi === 'siram') {
            q += '&menit=' + encodeURIComponent(aksiTertunda.param);
        } else if (aksiTertunda.aksi === 'mode') {
            q += '&nilai=' + encodeURIComponent(aksiTertunda.param);
        }
        q += '&pin=' + encodeURIComponent(pin);

        const res = await fetch('/kontrol?' + q, { method: 'POST', cache: 'no-store' });
        const d = await res.json().catch(() => ({}));
        if (!res.ok || !d.ok) {
            pesan.textContent = d.pesan || ('Gagal (HTTP ' + res.status + ')');
            return;
        }
        document.getElementById('dlgKontrol').close();
        aksiTertunda = null;
        ambilStatusKontrol();
    } catch (err) {
        pesan.textContent = 'Alat tidak terjangkau.';
    } finally {
        sedangKirim = false;
    }
}

document.addEventListener('DOMContentLoaded', () => {
    document.querySelectorAll('.btn-aksi').forEach(b => {
        b.addEventListener('click', () => {
            const aksi = b.dataset.aksi;
            if (aksi === 'stop') { kirimStop(); return; }
            if (aksi === 'mode') {
                const nilai = b.dataset.nilai;
                if (nilai === statusKontrol.mode.toLowerCase()) return;
                bukaDialog('mode', nilai);
                return;
            }
            if (aksi === 'siram') { bukaDialog('siram', Number(b.dataset.menit)); return; }
            bukaDialog(aksi, 0);
        });
    });
    document.getElementById('formKontrol').addEventListener('submit', kirimAksi);
    document.getElementById('dlgBatal').addEventListener('click', () => document.getElementById('dlgKontrol').close());
    ambilStatusKontrol();
});

function downloadCSV() {
    const csvRows = dataLog.map(row =>
        row.map(val => `"${String(val).replace(/"/g, '""')}"`).join(",")
    );
    const blob = new Blob(["\uFEFF" + csvRows.join("\r\n")], { type: "text/csv;charset=utf-8;" });
    const url = URL.createObjectURL(blob);
    const link = document.createElement("a");
    const tgl = new Date().toISOString().slice(0, 19).replace(/[:T]/g, "-");

    link.setAttribute("href", url);
    link.setAttribute("download", `Laporan_Irigasi_FreeRTOS_${tgl}.csv`);
    document.body.appendChild(link);
    link.click();
    document.body.removeChild(link);
    URL.revokeObjectURL(url);
}
