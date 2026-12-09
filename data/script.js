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

// ===== Kontrol manual =====
let aksiTertunda = null;
let sedangKirim = false;
let timerStatus = null;

function perbaruiKontrol(data) {
    const diag = String(data.diagnosis || '').toUpperCase();
    const terkunci = diag === 'OVERCURRENT' || diag === 'NO-LOAD/DRY';
    const btn = document.getElementById('btnReset');
    if (!btn) return;
    btn.disabled = !terkunci;
    btn.classList.toggle('menonjol', terkunci);
    document.getElementById('infoReset').textContent = terkunci ? 'Pompa terkunci: ' + diag : 'Aktif saat pompa terkunci';
}

function formatSisa(detik) {
    const m = Math.floor(detik / 60);
    const s = detik % 60;
    return String(m).padStart(2, '0') + ':' + String(s).padStart(2, '0');
}

async function ambilStatusKontrol() {
    clearTimeout(timerStatus);
    const label = document.getElementById('kontrolStatus');
    const batal = document.getElementById('btnBatal');
    try {
        const res = await fetch('/status_kontrol?t=' + Date.now(), { cache: 'no-store' });
        if (!res.ok) throw new Error('HTTP ' + res.status);
        const d = await res.json();
        label.className = '';
        if (d.jeda_detik > 0) {
            label.textContent = 'Jeda ' + formatSisa(d.jeda_detik);
            label.className = 'warn';
        } else if (d.siram_detik > 0) {
            label.textContent = 'Siram ' + formatSisa(d.siram_detik);
        } else {
            label.textContent = 'Otomatis';
        }
        batal.hidden = !(d.jeda_detik > 0 || d.siram_detik > 0);
    } catch (e) {
        label.textContent = 'Offline';
        label.className = 'danger';
    } finally {
        timerStatus = setTimeout(ambilStatusKontrol, 2000);
    }
}

function bukaDialog(aksi, menit) {
    const teks = {
        reset: ['Reset Kunci', 'Melepas kunci proteksi. Jika penyebabnya belum diperbaiki, pompa bisa terkunci lagi.'],
        siram: ['Siram Sekarang', 'Pompa menyala ' + menit + ' menit. Berhenti otomatis jika tanah di atas 60%, air habis, atau proteksi aktif.'],
        jeda: ['Jeda Otomatis', 'Pompa ditahan mati ' + menit + ' menit, tidak menyala walau tanah kering.'],
        batal: ['Batalkan', 'Membatalkan siram atau jeda dan kembali ke mode otomatis.']
    }[aksi];
    aksiTertunda = { aksi: aksi, menit: menit };
    document.getElementById('dlgJudul').textContent = teks[0];
    document.getElementById('dlgIsi').textContent = teks[1];
    document.getElementById('dlgPesan').textContent = '';
    document.getElementById('pinKontrol').value = '';
    document.getElementById('dlgKontrol').showModal();
    document.getElementById('pinKontrol').focus();
}

async function kirimAksi(e) {
    e.preventDefault();
    if (!aksiTertunda || sedangKirim) return;
    const pesan = document.getElementById('dlgPesan');
    const pin = document.getElementById('pinKontrol').value;
    if (!pin) { pesan.textContent = 'Isi PIN dulu.'; return; }
    sedangKirim = true;
    try {
        const q = 'aksi=' + aksiTertunda.aksi + '&menit=' + aksiTertunda.menit + '&pin=' + encodeURIComponent(pin);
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
    if (!document.getElementById('dlgKontrol')) return;
    document.querySelectorAll('.btn-aksi, .btn-batal').forEach(b => {
        b.addEventListener('click', () => {
            const aksi = b.dataset.aksi;
            let menit = 0;
            if (aksi === 'siram') menit = Number(document.getElementById('menitSiram').value);
            if (aksi === 'jeda') menit = Number(document.getElementById('menitJeda').value);
            bukaDialog(aksi, menit);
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