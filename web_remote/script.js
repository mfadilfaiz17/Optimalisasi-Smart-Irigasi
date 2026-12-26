let dataLog = [['No', 'Waktu', 'Uptime (ms)', 'Kelembapan Tanah (%)', 'Status Air', 'Arus Pompa (A)', 'Status Pompa', 'Diagnosis Sistem']];

let aksiTertunda = null;
let sedangKirim = false;
let ackPendingId = null;
let ackTimer = null;
let lastStatusRef = null;
let lastAckRef = null;
let mqttConnected = false;
let alatOnline = false;
let statusKontrol = { mode: 'OTOMATIS', siram_detik: 0, terkunci: false, kunci_manual: false, percobaan_dry: 0, tunggu_detik: 0 };
let dataTerakhir = { diagnosis: 'STANDBY', tanah: 0, airAda: true };

function formatSisa(detik) {
    const total = Math.max(0, Math.floor(Number(detik) || 0));
    const m = Math.floor(total / 60);
    const s = total % 60;
    return String(m).padStart(2, '0') + ':' + String(s).padStart(2, '0');
}

function setText(id, teks) {
    const el = document.getElementById(id);
    if (el && el.textContent !== teks) el.textContent = teks;
}

function buatId() {
    return 'w-' + Date.now().toString(36) + '-' + Math.random().toString(36).slice(2, 6);
}

function isPumpLocked(diag) {
    return Boolean(statusKontrol.terkunci) || diag === 'OVERCURRENT' || diag === 'DRY RUN' || diag === 'NO-LOAD/DRY';
}

function segarkanTampilanKontrol() {
    const d = statusKontrol;
    const diag = dataTerakhir.diagnosis;
    const isManual = d.mode === 'MANUAL';
    const terkunci = isPumpLocked(diag);
    const siramJalan = d.siram_detik > 0;
    const siapKontrol = mqttConnected && alatOnline;

    const label = document.getElementById('kontrolStatus');
    if (label) {
        if (!mqttConnected) {
            label.textContent = 'MQTT Terputus';
            label.className = 'danger';
        } else if (!alatOnline) {
            label.textContent = 'Alat Offline';
            label.className = 'danger';
        } else {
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
        }
    }

    const btnAuto = document.getElementById('btnModeOtomatis');
    const btnManual = document.getElementById('btnModeManual');
    if (btnAuto && btnManual) {
        btnAuto.classList.toggle('aktif', !isManual);
        btnManual.classList.toggle('aktif', isManual);
        btnAuto.setAttribute('aria-pressed', String(!isManual));
        btnManual.setAttribute('aria-pressed', String(isManual));
        btnAuto.disabled = !siapKontrol || (isManual && (siramJalan || (terkunci && d.kunci_manual)));
        btnManual.disabled = !siapKontrol;
    }

    const grupSiram = document.getElementById('grupSiram');
    if (grupSiram) {
        grupSiram.hidden = !isManual;
        let alasan = '';
        if (!mqttConnected) alasan = 'Hubungkan MQTT terlebih dahulu';
        else if (!alatOnline) alasan = 'Alat sedang offline';
        else if (terkunci) alasan = 'Pompa terkunci, gunakan Reset';
        else if (!dataTerakhir.airAda) alasan = 'Air kosong';
        else if (dataTerakhir.tanah > 60) alasan = 'Tanah sudah di atas 60%';
        else if (d.tunggu_detik > 0) alasan = 'Menunggu dry run selesai';
        const bisaSiram = alasan === '' && !siramJalan;
        ['btnSiram1', 'btnSiram3', 'btnSiram5'].forEach(id => {
            const b = document.getElementById(id);
            if (!b) return;
            b.disabled = !bisaSiram;
            b.hidden = siramJalan;
        });
        const btnStop = document.getElementById('btnStop');
        if (btnStop) {
            btnStop.hidden = !siramJalan;
            btnStop.disabled = !siapKontrol;
        }
        setText('infoSiram', siramJalan ? 'Berhenti otomatis saat timer habis atau tanah di atas 60%' : alasan);
    }

    const grupReset = document.getElementById('grupReset');
    if (grupReset) {
        grupReset.hidden = !terkunci;
        const btnReset = document.getElementById('btnReset');
        if (btnReset) btnReset.disabled = !siapKontrol || !dataTerakhir.airAda;
        const coba = d.percobaan_dry > 0 ? ' (percobaan ' + d.percobaan_dry + 'x)' : '';
        setText('infoReset', dataTerakhir.airAda ? 'Setelah Reset kembali ke Otomatis' + coba : 'Isi air dulu, baru Reset');
    }
}

function tanganiStatus(d) {
    if (!d || typeof d !== 'object') return;

    const airAda = d.air === 'Tersedia' || d.air === true || d.air === 'ADA';
    const airStr = airAda ? 'Tersedia' : 'Kosong';
    const tanahNum = Number(d.tanah) || 0;
    const arusFormatted = Number(d.arus || 0).toFixed(3);
    const pompaStr = (typeof d.pompa === 'boolean') ? (d.pompa ? 'AKTIF' : 'MATI') : String(d.pompa || '-');
    const diagStr = String(d.diagnosis || '-');

    setText('val_tanah', String(tanahNum));
    setText('val_air', airStr);
    setText('val_arus', arusFormatted);
    setText('val_pompa', pompaStr);
    setText('val_diagnosis', diagStr);

    dataTerakhir = {
        diagnosis: diagStr.toUpperCase(),
        tanah: tanahNum,
        airAda: airAda
    };
    statusKontrol = {
        mode: String(d.mode || 'OTOMATIS').toUpperCase(),
        siram_detik: Number(d.siram_detik) || 0,
        terkunci: Boolean(d.terkunci),
        kunci_manual: Boolean(d.kunci_manual),
        percobaan_dry: Number(d.percobaan_dry) || 0,
        tunggu_detik: Number(d.tunggu_detik) || 0
    };
    segarkanTampilanKontrol();

    const sekarang = new Date();
    const waktuSekarang = sekarang.toLocaleTimeString('id-ID', { hour12: false });
    const nomorUrut = dataLog.length;
    const uptime = d.uptime_ms ?? 0;

    dataLog.push([nomorUrut, waktuSekarang, uptime, tanahNum, airStr, arusFormatted, pompaStr, diagStr]);
    setText('logCount', nomorUrut + ' data terekam');

    const tbody = document.getElementById('logBody');
    if (!tbody) return;
    const row = tbody.insertRow(0);
    const cells = [waktuSekarang, String(uptime), tanahNum + '%', airStr, arusFormatted + ' A', pompaStr, diagStr];
    cells.forEach((val, idx) => {
        const td = row.insertCell();
        if (idx === 5) {
            const b = document.createElement('b');
            b.textContent = val;
            td.appendChild(b);
        } else {
            td.textContent = val;
        }
    });
    while (tbody.rows.length > 10) {
        tbody.deleteRow(tbody.rows.length - 1);
    }
}

function tanganiAck(ack) {
    if (!ack || typeof ack !== 'object') return;
    if (!ackPendingId || ack.id !== ackPendingId) return;

    clearTimeout(ackTimer);
    ackTimer = null;
    ackPendingId = null;
    sedangKirim = false;

    const dlg = document.getElementById('dlgKontrol');
    const pesan = document.getElementById('dlgPesan');
    if (ack.ok) {
        if (dlg && dlg.open) dlg.close();
        aksiTertunda = null;
    } else if (pesan) {
        pesan.textContent = ack.pesan || ('Gagal (kode ' + ack.kode + ')');
    }
}

function tanganiMqttState(snapshot) {
    if (!snapshot) return;
    mqttConnected = Boolean(snapshot.connected);
    alatOnline = Boolean(mqttConnected && snapshot.deviceOnline);

    if (!mqttConnected && sedangKirim) {
        clearTimeout(ackTimer);
        ackTimer = null;
        ackPendingId = null;
        sedangKirim = false;
        const pesan = document.getElementById('dlgPesan');
        if (pesan) pesan.textContent = 'Koneksi MQTT terputus.';
    }

    if (snapshot.lastStatus && snapshot.lastStatus !== lastStatusRef) {
        lastStatusRef = snapshot.lastStatus;
        tanganiStatus(snapshot.lastStatus);
    } else if (!lastStatusRef && !mqttConnected) {
        setText('val_air', '-');
    }

    if (snapshot.lastAck && snapshot.lastAck !== lastAckRef) {
        lastAckRef = snapshot.lastAck;
        tanganiAck(snapshot.lastAck);
    }

    segarkanTampilanKontrol();
}

function bukaDialog(aksi, param) {
    if (!mqttConnected || !alatOnline) return;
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
    setText('dlgJudul', teks[0]);
    setText('dlgIsi', teks[1]);
    setText('dlgPesan', '');
    const pinEl = document.getElementById('pinKontrol');
    if (pinEl) pinEl.value = '';
    const dlg = document.getElementById('dlgKontrol');
    if (dlg) dlg.showModal();
    if (pinEl) pinEl.focus();
}

function kirimPerintah(payload) {
    if (!window.IrrigationMqtt) return false;
    return window.IrrigationMqtt.publishCmd(payload);
}

function kirimStop() {
    kirimPerintah({ id: buatId(), aksi: 'stop' });
}

function kirimAksi(e) {
    e.preventDefault();
    if (!aksiTertunda || sedangKirim) return;
    const pesan = document.getElementById('dlgPesan');
    const pinEl = document.getElementById('pinKontrol');
    const pin = pinEl ? pinEl.value : '';
    if (!pin) {
        if (pesan) pesan.textContent = 'Isi PIN dulu.';
        return;
    }
    if (!mqttConnected || !alatOnline) {
        if (pesan) pesan.textContent = 'Alat sedang offline.';
        return;
    }

    const id = buatId();
    const payload = { id: id, aksi: aksiTertunda.aksi, pin: pin };
    if (aksiTertunda.aksi === 'siram') {
        payload.menit = Number(aksiTertunda.param);
    } else if (aksiTertunda.aksi === 'mode') {
        payload.nilai = aksiTertunda.param;
    }

    sedangKirim = true;
    ackPendingId = id;
    if (pesan) pesan.textContent = 'Mengirim perintah...';
    if (!kirimPerintah(payload)) {
        ackPendingId = null;
        sedangKirim = false;
        if (pesan) pesan.textContent = 'Gagal mengirim: MQTT terputus.';
        return;
    }

    clearTimeout(ackTimer);
    ackTimer = setTimeout(() => {
        if (ackPendingId === id) {
            ackPendingId = null;
            sedangKirim = false;
            if (pesan) pesan.textContent = 'Tidak ada balasan dari alat (timeout).';
        }
    }, 8000);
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
    const formKontrol = document.getElementById('formKontrol');
    if (formKontrol) formKontrol.addEventListener('submit', kirimAksi);
    const dlgBatal = document.getElementById('dlgBatal');
    if (dlgBatal) {
        dlgBatal.addEventListener('click', () => {
            clearTimeout(ackTimer);
            ackPendingId = null;
            sedangKirim = false;
            const dlg = document.getElementById('dlgKontrol');
            if (dlg) dlg.close();
        });
    }

    if (window.IrrigationMqtt) {
        window.IrrigationMqtt.subscribe(tanganiMqttState);
        tanganiMqttState(window.IrrigationMqtt.getState());
    } else {
        segarkanTampilanKontrol();
    }
});

function downloadCSV() {
    const csvRows = dataLog.map(row =>
        row.map(val => `"${String(val).replace(/"/g, '""')}"`).join(',')
    );
    const blob = new Blob(['\uFEFF' + csvRows.join('\r\n')], { type: 'text/csv;charset=utf-8;' });
    const url = URL.createObjectURL(blob);
    const link = document.createElement('a');
    const tgl = new Date().toISOString().slice(0, 19).replace(/[:T]/g, '-');

    link.setAttribute('href', url);
    link.setAttribute('download', `Laporan_Irigasi_MQTT_${tgl}.csv`);
    document.body.appendChild(link);
    link.click();
    document.body.removeChild(link);
    URL.revokeObjectURL(url);
}
