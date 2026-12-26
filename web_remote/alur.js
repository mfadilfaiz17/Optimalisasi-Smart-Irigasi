// Visualisasi Alur Sistem Irigasi IoT (MQTT Remote + Simulasi Lokal)
(() => {
  const SKENARIO = {
    STANDBY:        { tanah: 52, air: 'Tersedia', pompa: 'MATI',  arus: 0.000, diagnosis: 'STANDBY',        uptime_ms: 12500 },
    NORMAL:         { tanah: 32, air: 'Tersedia', pompa: 'AKTIF', arus: 0.280, diagnosis: 'IRIGASI NORMAL', uptime_ms: 24750 },
    DRY_RUN_AIR:    { tanah: 28, air: 'Kosong',   pompa: 'MATI',  arus: 0.000, diagnosis: 'RISIKO DRY-RUN', uptime_ms: 31000 },
    OVERCURRENT:    { tanah: 30, air: 'Tersedia', pompa: 'MATI',  arus: 0.520, diagnosis: 'OVERCURRENT',    uptime_ms: 42250 },
    DRY_RUN:        { tanah: 29, air: 'Tersedia', pompa: 'MATI',  arus: 0.040, diagnosis: 'NO-LOAD/DRY',    uptime_ms: 53500 },
    DRY_RUN_TUNGGU: { tanah: 31, air: 'Tersedia', pompa: 'MATI',  arus: 0.030, diagnosis: 'DRY RUN TUNGGU', uptime_ms: 58200, tunggu_detik: 45 }
  };

  // Rincian per kondisi: [penyebab, tindakan sistem, selanjutnya]
  const KONDISI = {
    'INIT': ['Alat baru menyala.', 'Sensor sedang disiapkan.', 'Kontrol mulai setelah sekitar 5 detik.'],
    'STANDBY': ['Tanah belum perlu disiram.', 'Pompa mati, sistem memantau.', 'Pompa menyala jika tanah di bawah 40%.'],
    'IRIGASI AKTIF': ['Tanah kering dan air sungai tersedia.', 'Pompa baru dinyalakan.', 'Arus diperiksa setelah 2 detik.'],
    'IRIGASI NORMAL': ['Arus pompa dalam batas aman (0.145 - 0.45 A).', 'Air sungai dipompa ke sawah.', 'Pompa mati jika tanah di atas 60%.'],
    'TANAH CUKUP': ['Tanah sudah di atas 60%.', 'Pompa dimatikan.', 'Sistem kembali memantau.'],
    'TANAH BASAH': ['Tanah di atas 60%.', 'Pompa tidak dijalankan.', 'Sistem terus memantau.'],
    'RISIKO DRY-RUN': ['Air sungai tidak terdeteksi pelampung.', 'Pompa ditahan mati.', 'Normal kembali sekitar 5 detik setelah air tersedia.'],
    'OVERCURRENT': ['Arus pompa di atas 0.45 A.', 'Pompa diputus dan dikunci.', 'Periksa pompa. Lepas kunci lewat tombol Reset Kunci, reset serial r, atau tanah di atas 60%.'],
    'NO-LOAD/DRY': ['Arus pompa di bawah 0.145 A (tanpa beban).', 'Pompa diputus dan dikunci.', 'Periksa pipa isap. Lepas kunci lewat tombol Reset Kunci, reset serial r, atau tanah di atas 60%.'],
    'DRY RUN': ['Arus pompa di bawah 0.145 A (tanpa beban).', 'Pompa diputus dan dikunci.', 'Periksa pipa isap dan air sungai lalu gunakan Reset Kunci.'],
    'DRY RUN TUNGGU': ['Percobaan pompa sebelumnya terdeteksi tanpa beban.', 'Sistem menunggu jeda sebelum mencoba ulang.', 'Pastikan air terisi penuh dan pipa isap terendam.']
  };

  const PENTING = ['IRIGASI AKTIF', 'TANAH CUKUP', 'RISIKO DRY-RUN', 'OVERCURRENT', 'NO-LOAD/DRY', 'DRY RUN', 'DRY RUN TUNGGU'];

  const INFO = {
    box: ['Box Sistem IoT', 'Terpasang di tiang tengah sawah. Berisi ESP32 (FreeRTOS dua core), relay pompa, sensor arus INA219, dan LCD 16x2. Mengirim telemetri ke broker EMQX lewat WiFi/MQTT.',
      d => {
        const k = KONDISI[d.diagnosis];
        const rows = k ? [['Penyebab', k[0]], ['Tindakan', k[1]], ['Selanjutnya', k[2]]] : [];
        if (d.tunggu_detik > 0) rows.push(['Sisa Jeda', d.tunggu_detik + ' detik']);
        return rows;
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
  let liveTerakhir = null;
  let koneksiKelas = 'offline';
  let koneksiLabel = 'Menunggu MQTT';
  let halamanLCD = 0;
  let isiPanel = '';

  function normalisasiData(data) {
    const airAda = data.air === 'Tersedia' || data.air === true || data.air === 'ADA';
    const pompaAktif = (typeof data.pompa === 'boolean') ? data.pompa : String(data.pompa || '').toUpperCase() === 'AKTIF';
    return {
      tanah: Math.max(0, Math.min(100, Number(data.tanah) || 0)),
      air: airAda ? 'Tersedia' : 'Kosong',
      pompa: pompaAktif ? 'AKTIF' : 'MATI',
      arus: Number(data.arus) || 0,
      diagnosis: String(data.diagnosis || 'STANDBY').toUpperCase(),
      uptime: Number(data.uptime_ms) || 0,
      tunggu_detik: Math.max(0, Number(data.tunggu_detik) || 0)
    };
  }

  function setKoneksi(cls, label) {
    koneksiKelas = cls || '';
    koneksiLabel = label || '';
    const st = $('infoStatus');
    if (st) st.className = koneksiKelas;
    tampilkanInfo();
  }

  function tampilkanInfo() {
    const info = INFO[dipilih];
    const panel = $('infoPanel');
    const statusEl = $('infoStatus');
    if (!info || !panel || !statusEl) return;

    const baris = terakhir ? info[2](terakhir) : [];
    const status = dipilih !== 'box'
      ? ''
      : mode === 'LIVE' && koneksiKelas === 'offline'
        ? koneksiLabel
        : terakhir
          ? (mode === 'LIVE' ? terakhir.diagnosis : 'Simulasi: ' + terakhir.diagnosis)
          : koneksiLabel;
    const warna = panel.dataset.warna || '';
    const tanda = JSON.stringify([dipilih, status, baris, warna, koneksiKelas]);
    if (tanda === isiPanel) return;
    isiPanel = tanda;

    $('infoTitle').textContent = info[0];
    $('infoDesc').textContent = info[1];
    statusEl.textContent = status;
    statusEl.className = koneksiKelas;
    statusEl.hidden = !status;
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
    const lcd1 = $('lcd1');
    const lcd2 = $('lcd2');
    if (!lcd1 || !lcd2) return;
    if (!terakhir) {
      lcd1.textContent = 'SISTEM IRIGASI';
      lcd2.textContent = mode === 'LIVE' ? 'Menunggu MQTT' : 'Siap simulasi';
      return;
    }
    const d = terakhir;
    const singkat = {
      'TANAH BASAH': 'BASAH',
      'TANAH CUKUP': 'CUKUP',
      'IRIGASI AKTIF': 'AKTIF',
      'IRIGASI NORMAL': 'NORMAL',
      'RISIKO DRY-RUN': 'AIR HABIS',
      'OVERCURRENT': 'OVERCURR',
      'NO-LOAD/DRY': 'DRY-RUN',
      'DRY RUN': 'DRY-RUN',
      'DRY RUN TUNGGU': 'TUNGGU'
    };
    const hal1 = halamanLCD < 2;
    lcd1.textContent = hal1 ? 'Tanah : ' + d.tanah + '%' : 'Pompa : ' + d.pompa;
    lcd2.textContent = hal1 ? 'Air   : ' + d.air.toUpperCase() : d.arus.toFixed(2) + 'A ' + (singkat[d.diagnosis] || d.diagnosis);
  }

  function render(data, isSimulasi) {
    const d = normalisasiData(data);
    terakhir = d;

    const nyala = d.pompa === 'AKTIF';
    const over = d.diagnosis === 'OVERCURRENT';
    const kosong = d.diagnosis === 'NO-LOAD/DRY' || d.diagnosis === 'DRY RUN';
    const tunggu = d.diagnosis === 'DRY RUN TUNGGU';
    const bahaya = over || kosong || d.diagnosis === 'RISIKO DRY-RUN';
    const cukup = d.diagnosis === 'TANAH CUKUP' || d.diagnosis === 'TANAH BASAH';
    const led = bahaya ? 'led-red' : tunggu ? 'led-yellow' : nyala ? 'led-green' : cukup ? 'led-blue' : 'led-yellow';

    const kelas = [d.tanah < 40 ? 'soil-dry' : d.tanah > 60 ? 'soil-wet' : 'soil-ok', led];
    if (nyala) kelas.push('pumping');
    if (d.air === 'Kosong') kelas.push('dry');
    if (bahaya) kelas.push('fault');
    if (over || kosong) kelas.push('fault-lock');
    if (over) kelas.push('fault-over');
    if (kosong || tunggu) kelas.push('fault-empty');
    if (PENTING.includes(d.diagnosis)) kelas.push('notify');

    const scene = $('scene');
    if (scene) scene.setAttribute('class', kelas.join(' '));

    const waText = $('waText1');
    if (waText) waText.textContent = d.diagnosis;
    const uptimeEl = $('uptimeText');
    if (uptimeEl) uptimeEl.textContent = (isSimulasi ? 'Simulasi â€¢ ' : '') + d.uptime + ' ms';
    const panel = $('infoPanel');
    if (panel) panel.dataset.warna = bahaya ? 'danger' : nyala ? 'ok' : cukup ? 'full' : tunggu ? '' : '';

    renderLCD();
    tampilkanInfo();
  }

  function setOfflineScene(label) {
    const scene = $('scene');
    if (scene) {
      scene.classList.add('paused', 'offline');
    }
    const uptimeEl = $('uptimeText');
    if (uptimeEl) uptimeEl.textContent = liveTerakhir ? liveTerakhir.uptime_ms + ' ms' : '0 ms';
    setKoneksi('offline', label);
    renderLCD();
  }

  function terapkanStateMqtt(snapshot) {
    if (snapshot && snapshot.lastStatus) {
      liveTerakhir = snapshot.lastStatus;
    }
    if (mode !== 'LIVE') return;

    if (!snapshot || !snapshot.connected) {
      terakhir = liveTerakhir ? normalisasiData(liveTerakhir) : null;
      setOfflineScene('Offline â€” hubungkan di tab MQTT atau pilih mode simulasi');
      return;
    }
    if (!snapshot.deviceOnline) {
      terakhir = liveTerakhir ? normalisasiData(liveTerakhir) : null;
      setOfflineScene('Alat ESP32 offline (menunggu status online)');
      return;
    }
    if (!liveTerakhir) {
      terakhir = null;
      setOfflineScene('Terhubung, menunggu data sensor...');
      return;
    }

    setKoneksi('live', 'Live ESP32');
    render(liveTerakhir, false);
  }

  function pilihMode(baru) {
    if (baru !== 'LIVE' && !SKENARIO[baru]) return;
    mode = baru;
    document.querySelectorAll('.mode-btn').forEach(b => {
      const aktif = b.dataset.mode === mode;
      b.classList.toggle('active', aktif);
      b.setAttribute('aria-pressed', String(aktif));
    });

    if (mode === 'LIVE') {
      const snap = window.IrrigationMqtt ? window.IrrigationMqtt.getState() : null;
      terapkanStateMqtt(snap);
    } else {
      setKoneksi('sim', 'Simulasi');
      render(SKENARIO[mode], true);
    }
  }

  function pilihObjek(el) {
    dipilih = el.dataset.info;
    document.querySelectorAll('.hot').forEach(h => h.classList.toggle('selected', h === el));
    tampilkanInfo();
  }

  function buatPadi() {
    const rice = $('rice');
    if (!rice) return;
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
    rice.innerHTML = isi;
  }

  document.addEventListener('DOMContentLoaded', () => {
    buatPadi();
    const modeGroup = $('modeGroup');
    if (modeGroup) {
      modeGroup.addEventListener('click', e => {
        const tombol = e.target.closest('.mode-btn');
        if (tombol) pilihMode(tombol.dataset.mode);
      });
    }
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
      const scene = $('scene');
      if (!scene || scene.classList.contains('paused')) return;
      halamanLCD = (halamanLCD + 1) % 4;
      renderLCD();
    }, 1000);

    if (window.IrrigationMqtt) {
      window.IrrigationMqtt.subscribe(terapkanStateMqtt);
    }
    pilihMode('LIVE');
  });
})();
