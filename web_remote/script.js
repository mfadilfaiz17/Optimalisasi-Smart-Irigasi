const TOPIC_STATUS = 'irigasi/esp32-01/status';
const TOPIC_ONLINE = 'irigasi/esp32-01/availability';
const TOPIC_CMD    = 'irigasi/esp32-01/cmd';
const TOPIC_ACK    = 'irigasi/esp32-01/ack';

let mqttClient = null;
let alatOnline = false;
let dataLog = [['No', 'Waktu', 'Uptime (ms)', 'Kelembapan Tanah (%)', 'Status Air', 'Arus Pompa (A)', 'Status Pompa', 'Diagnosis Sistem']];

let aksiTertunda = null;
let sedangKirim = false;
let ackPendingId = null;
let ackTimer = null;
let statusKontrol = { mode: 'OTOMATIS', siram_detik: 0, terkunci: false, kunci_manual: false, percobaan_dry: 0, tunggu_detik: 0 };
let dataTerakhir = { diagnosis: 'STANDBY', tanah: 0, airAda: true };

function setBadge(id, teks, kelas) {
    const el = document.getElementById(id);
    if (!el) return;
    el.textContent = teks;
    el.className = 'badge-mqtt' + (kelas ? ' ' + kelas : '');
}

function formatSisa(detik) {
    const m = Math.floor(detik / 60);
    const s = detik % 60;
    return String(m).padStart(2, '0') + ':' + String(s).padStart(2, '0');
}

function setText(id, teks) {
    const el = document.getElementById(id);
    if (el && el.textContent !== teks) el.textContent = teks;
}

function buatId() {
    return 'w-' + Date.now().toString(36) + '-' + Math.random().toString(36).slice(2, 6);
}

function segarkanTampilanKontrol() {
    const d = statusKontrol;
    const diag = dataTerakhir.diagnosis;
    const isManual = d.mode === 'MANUAL';
    const terkunci = Boolean(d.terkunci) || diag === 'OVERCURRENT' || diag === 'DRY RUN';
    const siramJalan = d.siram_detik > 0;

    const label = document.getElementById('kontrolStatus');
    if (!mqttClient || !mqttClient.connected || !alatOnline) {
        label.textContent = 'Offline';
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

    const btnAuto = document.getElementById('btnModeOtomatis');
    const btnManual = document.getElementById('btnModeManual');
    btnAuto.classList.toggle('aktif', !isManual);
    btnManual.classList.toggle('aktif', isManual);
    btnAuto.setAttribute('aria-pressed', String(!isManual));
    btnManual.setAttribute('aria-pressed', String(isManual));
    btnAuto.disabled = !alatOnline || (isManual && (siramJalan || (terkunci && d.kunci_manual)));
    btnManual.disabled = !alatOnline;

    const grupSiram = document.getElementById('grupSiram');
    grupSiram.hidden = !isManual;
    let alasan = '';
    if (!alatOnline) alasan = 'Alat sedang offline';
    else if (terkunci) alasan = 'Pompa terkunci, gunakan Reset';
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
    document.getElementById('btnStop').disabled = !alatOnline;
    setText('infoSiram', siramJalan ? 'Berhenti otomatis saat timer habis atau tanah di atas 60%' : alasan);

    const grupReset = document.getElementById('grupReset');
    grupReset.hidden = !terkunci;
    const btnReset = document.getElementById('btnReset');
    btnReset.disabled = !alatOnline || !dataTerakhir.airAda;
    const coba = d.percobaan_dry > 0 ? ' (percobaan ' + d.percobaan_dry + 'x)' : '';
    setText('infoReset', dataTerakhir.airAda ? 'Setelah Reset kembali ke Otomatis' + coba : 'Isi air dulu, baru Reset');
}

function tanganiStatus(payloadStr) {
    let d;
    try {
        d = JSON.parse(payloadStr);
    } catch (e) {
        return;
    }

    const airAda = d.air === 'Tersedia' || d.air === true || d.air === 'ADA';
    const arusFormatted = Number(d.arus || 0).toFixed(3);
    const pompaStr = (typeof d.pompa === 'boolean') ? (d.pompa ? 'AKTIF' : 'MATI') : (d.pompa || '-');
    const diagStr = String(d.diagnosis || '-');

    document.getElementById('val_tanah').innerText = d.tanah ?? 0;
    document.getElementById('val_air').innerText = airAda ? 'Tersedia' : 'Kosong';
    document.getElementById('val_arus').innerText = arusFormatted;
    document.getElementById('val_pompa').innerText = pompaStr;
    document.getElementById('val_diagnosis').innerText = diagStr;

    dataTerakhir = {
        diagnosis: diagStr.toUpperCase(),
        tanah: Number(d.tanah) || 0,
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

    dataLog.push([nomorUrut, waktuSekarang, uptime, dataTerakhir.tanah, airAda ? 'Tersedia' : 'Kosong', arusFormatted, pompaStr, diagStr]);
    document.getElementById('logCount').innerText = nomorUrut + ' data terekam';

    const tbody = document.getElementById('logBody');
    const row = tbody.insertRow(0);
    row.innerHTML = `<td>${waktuSekarang}</td><td>${uptime}</td><td>${dataTerakhir.tanah}%</td><td>${airAda ? 'Tersedia' : 'Kosong'}</td><td>${arusFormatted} A</td><td><b>${pompaStr}</b></td><td>${diagStr}</td>`;
    while (tbody.rows.length > 10) {
        tbody.deleteRow(tbody.rows.length - 1);
    }
}

function tanganiAck(payloadStr) {
    let ack;
    try {
        ack = JSON.parse(payloadStr);
    } catch (e) {
        return;
    }
    if (!ackPendingId || ack.id !== ackPendingId) return;

    clearTimeout(ackTimer);
    ackTimer = null;
    ackPendingId = null;
    sedangKirim = false;

    const pesan = document.getElementById('dlgPesan');
    if (ack.ok) {
        if (document.getElementById('dlgKontrol').open) {
            document.getElementById('dlgKontrol').close();
        }
        aksiTertunda = null;
    } else {
        if (pesan) pesan.textContent = ack.pesan || ('Gagal (kode ' + ack.kode + ')');
    }
}

function putusMqtt() {
    if (mqttClient) {
        mqttClient.end(true);
        mqttClient = null;
    }
    alatOnline = false;
    clearTimeout(ackTimer);
    ackPendingId = null;
    sedangKirim = false;
    setBadge('badgeBroker', 'Broker: Terputus', '');
    setBadge('badgeAlat', 'Alat: -', '');
    document.getElementById('btnConnect').hidden = false;
    document.getElementById('btnDisconnect').hidden = true;
    segarkanTampilanKontrol();
}

function hubungkanMqtt(e) {
    e.preventDefault();
    putusMqtt();

    const host = document.getElementById('mqttHost').value.trim();
    const username = document.getElementById('mqttUser').value.trim();
    const password = document.getElementById('mqttPass').value;
    if (!host || !username || !password) return;

    const url = 'wss://' + host + ':8084/mqtt';
    const clientId = 'web-irigasi-' + Math.random().toString(16).slice(2, 10);

    setBadge('badgeBroker', 'Broker: Menghubungkan...', 'warn');
    mqttClient = mqtt.connect(url, {
        clientId: clientId,
        username: username,
        password: password,
        clean: true,
        connectTimeout: 8000,
        reconnectPeriod: 5000
    });

    mqttClient.on('connect', () => {
        setBadge('badgeBroker', 'Broker: Terhubung', 'ok');
        document.getElementById('btnConnect').hidden = true;
        document.getElementById('btnDisconnect').hidden = false;
        mqttClient.subscribe([TOPIC_ONLINE, TOPIC_STATUS, TOPIC_ACK]);
    });

    mqttClient.on('reconnect', () => {
        setBadge('badgeBroker', 'Broker: Menyambung ulang...', 'warn');
    });

    mqttClient.on('error', (err) => {
        console.warn('MQTT error:', err.message);
        setBadge('badgeBroker', 'Broker: Gagal (' + (err.message || 'auth') + ')', 'err');
    });

    mqttClient.on('close', () => {
        alatOnline = false;
        setBadge('badgeAlat', 'Alat: -', '');
        segarkanTampilanKontrol();
    });

    mqttClient.on('message', (topic, message) => {
        const teks = message.toString();
        if (topic === TOPIC_ONLINE) {
            alatOnline = (teks.trim().toLowerCase() === 'online');
            setBadge('badgeAlat', alatOnline ? 'Alat: Online' : 'Alat: Offline', alatOnline ? 'ok' : 'err');
            segarkanTampilanKontrol();
        } else if (topic === TOPIC_STATUS) {
            tanganiStatus(teks);
        } else if (topic === TOPIC_ACK) {
            tanganiAck(teks);
        }
    });
}

function bukaDialog(aksi, param) {
    if (!mqttClient || !mqttClient.connected || !alatOnline) return;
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

function kirimPerintah(payload) {
    if (!mqttClient || !mqttClient.connected) return false;
    mqttClient.publish(TOPIC_CMD, JSON.stringify(payload), { qos: 1, retain: false });
    return true;
}

function kirimStop() {
    kirimPerintah({ id: buatId(), aksi: 'stop' });
}

function kirimAksi(e) {
    e.preventDefault();
    if (!aksiTertunda || sedangKirim) return;
    const pesan = document.getElementById('dlgPesan');
    const pin = document.getElementById('pinKontrol').value;
    if (!pin) { pesan.textContent = 'Isi PIN dulu.'; return; }
    if (!mqttClient || !mqttClient.connected || !alatOnline) {
        pesan.textContent = 'Alat sedang offline.';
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
    pesan.textContent = 'Mengirim perintah...';
    kirimPerintah(payload);

    clearTimeout(ackTimer);
    ackTimer = setTimeout(() => {
        if (ackPendingId === id) {
            ackPendingId = null;
            sedangKirim = false;
            pesan.textContent = 'Tidak ada balasan dari alat (timeout).';
        }
    }, 8000);
}

document.addEventListener('DOMContentLoaded', () => {
    document.getElementById('formMqtt').addEventListener('submit', hubungkanMqtt);
    document.getElementById('btnDisconnect').addEventListener('click', putusMqtt);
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
    document.getElementById('dlgBatal').addEventListener('click', () => {
        clearTimeout(ackTimer);
        ackPendingId = null;
        sedangKirim = false;
        document.getElementById('dlgKontrol').close();
    });
    segarkanTampilanKontrol();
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
