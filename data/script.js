let dataLog = [["No", "Waktu", "Uptime (ms)", "Kelembapan Tanah (%)", "Status Air", "Arus Pompa (A)", "Status Pompa", "Diagnosis Sistem"]];
let sedangFetch = false;

function setKoneksi(kelas, teks) {
    document.getElementById('connWrap').className = 'conn-pill ' + kelas;
    document.getElementById('connBadge').textContent = teks;
}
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
        setKoneksi('live', 'Live ESP32');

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
        setKoneksi('', dataLog.length > 1 ? 'Offline (data terakhir)' : 'Offline');
        console.warn("Menunggu respons ESP32:", err.message);
    } finally {
        clearTimeout(timeoutId);
        sedangFetch = false;
        setTimeout(ambilDataSensor, INTERVAL_UPDATE_MS);
    }
}

document.addEventListener("DOMContentLoaded", ambilDataSensor);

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