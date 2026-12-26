// Sesi MQTT bersama untuk Dashboard, Alur Sistem, dan Tab MQTT (Netlify / Browser)
(() => {
  const TOPIC_STATUS = 'irigasi/esp32-01/status';
  const TOPIC_ONLINE = 'irigasi/esp32-01/availability';
  const TOPIC_CMD    = 'irigasi/esp32-01/cmd';
  const TOPIC_ACK    = 'irigasi/esp32-01/ack';
  const STORAGE_KEY  = 'irigasi_mqtt_cfg_v1';

  const listeners = new Set();
  let client = null;
  let redirectAfterConnect = false;
  let state = {
    brokerStatus: 'disconnected', // disconnected | connecting | connected | reconnecting | error
    brokerError: '',
    deviceOnline: false,
    lastStatus: null,
    lastAck: null,
    lastMessageAt: 0,
    config: { host: 'j28dfe0c.aka.ap-southeast-1.emqxsl.com', user: '', pass: '' }
  };

  function isConnected() {
    return Boolean(client && client.connected && state.brokerStatus === 'connected');
  }

  function loadSavedConfig() {
    try {
      const raw = sessionStorage.getItem(STORAGE_KEY);
      if (!raw) return;
      const parsed = JSON.parse(raw);
      if (parsed && typeof parsed === 'object') {
        if (parsed.host) state.config.host = parsed.host;
        state.config.user = parsed.user || '';
        state.config.pass = parsed.pass || '';
      }
    } catch (_) {}
  }

  function saveConfig(cfg) {
    state.config = { ...cfg };
    try {
      sessionStorage.setItem(STORAGE_KEY, JSON.stringify({ host: cfg.host, user: cfg.user, pass: cfg.pass }));
    } catch (_) {}
  }

  function getSnapshot() {
    return { ...state, connected: isConnected() };
  }

  function emit() {
    const snapshot = getSnapshot();
    listeners.forEach(fn => {
      try { fn(snapshot); } catch (_) {}
    });
  }

  function setBadge(el, text, cls) {
    if (!el) return;
    el.textContent = text;
    el.className = 'badge-mqtt' + (cls ? ' ' + cls : '');
  }

  function renderUI() {
    const brokerEl = document.getElementById('badgeBroker');
    const deviceEl = document.getElementById('badgeAlat');
    const infoEl = document.getElementById('mqttConnInfo');
    const connected = isConnected();

    if (state.brokerStatus === 'connecting') {
      setBadge(brokerEl, 'MQTT: Menghubungkan', 'warn');
      if (infoEl) infoEl.textContent = 'Status: Menghubungkan ke wss://' + state.config.host + ':8084/mqtt ...';
    } else if (state.brokerStatus === 'reconnecting') {
      setBadge(brokerEl, 'MQTT: Menyambung...', 'warn');
      if (infoEl) infoEl.textContent = 'Status: Koneksi terputus, mencoba menyambung ulang ke broker...';
    } else if (state.brokerStatus === 'error') {
      setBadge(brokerEl, 'MQTT: Gagal', 'err');
      if (infoEl) infoEl.textContent = 'Status: Gagal terhubung' + (state.brokerError ? ' (' + state.brokerError + ')' : '') + '. Periksa Host, Username, atau Password.';
    } else if (connected) {
      setBadge(brokerEl, 'MQTT: Terhubung', 'ok');
      if (infoEl) {
        infoEl.textContent = 'Status: Terhubung ke ' + state.config.host + ' | Alat ESP32: ' + (state.deviceOnline ? 'Online' : 'Offline (menunggu availability)') + '.';
      }
    } else {
      setBadge(brokerEl, 'MQTT: Terputus', '');
      if (infoEl) infoEl.textContent = 'Status: Belum terhubung ke broker.';
    }

    if (!connected) {
      setBadge(deviceEl, 'Alat: -', '');
    } else if (state.deviceOnline) {
      setBadge(deviceEl, 'Alat: Online', 'ok');
    } else {
      setBadge(deviceEl, 'Alat: Offline', 'err');
    }

    const btnConnect = document.getElementById('btnConnect');
    const btnDisconnect = document.getElementById('btnDisconnect');
    if (btnConnect && btnDisconnect) {
      const sedangAktif = state.brokerStatus === 'connecting' || state.brokerStatus === 'reconnecting' || connected;
      btnConnect.hidden = connected;
      btnConnect.textContent = state.brokerStatus === 'error' ? 'Coba Lagi' : 'Hubungkan';
      btnDisconnect.hidden = !sedangAktif && state.brokerStatus !== 'error';
      if (state.brokerStatus === 'connecting' || state.brokerStatus === 'reconnecting') {
        btnConnect.hidden = true;
      }
    }
  }

  function disconnect() {
    redirectAfterConnect = false;
    const oldClient = client;
    client = null;
    if (oldClient) {
      try { oldClient.end(true); } catch (_) {}
    }
    state.brokerStatus = 'disconnected';
    state.brokerError = '';
    state.deviceOnline = false;
    renderUI();
    emit();
  }

  function connect(cfg, options) {
    const host = (cfg?.host || '').trim();
    const user = (cfg?.user || '').trim();
    const pass = cfg?.pass || '';
    if (!host || !user || !pass) return false;

    if (typeof window.mqtt === 'undefined') {
      state.brokerStatus = 'error';
      state.brokerError = 'library MQTT gagal dimuat';
      renderUI();
      emit();
      return false;
    }

    saveConfig({ host, user, pass });
    disconnect();
    redirectAfterConnect = Boolean(options && options.redirectOnConnect);

    const url = 'wss://' + host + ':8084/mqtt';
    const clientId = 'web-irigasi-' + Math.random().toString(16).slice(2, 10);

    state.brokerStatus = 'connecting';
    state.brokerError = '';
    renderUI();
    emit();

    const currentClient = window.mqtt.connect(url, {
      clientId,
      username: user,
      password: pass,
      clean: true,
      connectTimeout: 8000,
      reconnectPeriod: 5000
    });
    client = currentClient;

    currentClient.on('connect', () => {
      if (client !== currentClient) return;
      state.brokerStatus = 'connected';
      state.brokerError = '';
      renderUI();
      currentClient.subscribe([TOPIC_ONLINE, TOPIC_STATUS, TOPIC_ACK]);
      emit();
      if (redirectAfterConnect) {
        redirectAfterConnect = false;
        if (document.body.dataset.view === 'mqtt' && typeof window.setActiveView === 'function') {
          window.setActiveView('dashboard');
        }
      }
    });

    currentClient.on('reconnect', () => {
      if (client !== currentClient) return;
      state.brokerStatus = 'reconnecting';
      state.deviceOnline = false;
      renderUI();
      emit();
    });

    currentClient.on('error', (err) => {
      if (client !== currentClient) return;
      redirectAfterConnect = false;
      state.brokerStatus = 'error';
      state.brokerError = (err && err.message) ? err.message : 'autentikasi ditolak';
      state.deviceOnline = false;
      renderUI();
      emit();
    });

    currentClient.on('close', () => {
      if (client !== currentClient) return;
      if (state.brokerStatus === 'connected') {
        state.brokerStatus = 'disconnected';
      }
      state.deviceOnline = false;
      renderUI();
      emit();
    });

    currentClient.on('message', (topic, message) => {
      if (client !== currentClient) return;
      const text = message.toString();
      state.lastMessageAt = Date.now();
      if (topic === TOPIC_ONLINE) {
        state.deviceOnline = text.trim().toLowerCase() === 'online';
        renderUI();
        emit();
      } else if (topic === TOPIC_STATUS) {
        try {
          state.lastStatus = JSON.parse(text);
          emit();
        } catch (_) {}
      } else if (topic === TOPIC_ACK) {
        try {
          state.lastAck = JSON.parse(text);
          emit();
        } catch (_) {}
      }
    });

    return true;
  }

  function publishCmd(payload) {
    if (!isConnected()) return false;
    client.publish(TOPIC_CMD, JSON.stringify(payload), { qos: 1, retain: false });
    return true;
  }

  function bindForm() {
    const form = document.getElementById('formMqtt');
    const hostInput = document.getElementById('mqttHost');
    const userInput = document.getElementById('mqttUser');
    const passInput = document.getElementById('mqttPass');
    const btnDisconnect = document.getElementById('btnDisconnect');

    loadSavedConfig();
    if (hostInput && state.config.host) hostInput.value = state.config.host;
    if (userInput && state.config.user) userInput.value = state.config.user;
    if (passInput && state.config.pass) passInput.value = state.config.pass;

    if (form) {
      form.addEventListener('submit', (e) => {
        e.preventDefault();
        connect({
          host: hostInput ? hostInput.value : state.config.host,
          user: userInput ? userInput.value : state.config.user,
          pass: passInput ? passInput.value : state.config.pass
        }, { redirectOnConnect: true });
      });
    }
    if (btnDisconnect) {
      btnDisconnect.addEventListener('click', disconnect);
    }
    renderUI();
  }

  document.addEventListener('DOMContentLoaded', bindForm);

  window.IrrigationMqtt = {
    connect,
    disconnect,
    publishCmd,
    getState: getSnapshot,
    subscribe: (fn) => {
      listeners.add(fn);
      return () => listeners.delete(fn);
    }
  };
})();
