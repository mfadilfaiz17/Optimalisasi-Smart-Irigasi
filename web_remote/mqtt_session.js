// Sesi MQTT bersama untuk Dashboard Remote & Alur Sistem (Netlify / Browser)
(() => {
  const TOPIC_STATUS = 'irigasi/esp32-01/status';
  const TOPIC_ONLINE = 'irigasi/esp32-01/availability';
  const TOPIC_CMD    = 'irigasi/esp32-01/cmd';
  const TOPIC_ACK    = 'irigasi/esp32-01/ack';
  const STORAGE_KEY  = 'irigasi_mqtt_cfg_v1';

  const listeners = new Set();
  let client = null;
  let state = {
    brokerStatus: 'disconnected', // disconnected | connecting | connected | reconnecting | error
    brokerText: 'MQTT: Terputus',
    brokerError: '',
    deviceOnline: false,
    lastStatus: null,
    lastAck: null,
    lastMessageAt: 0,
    config: { host: 'j28dfe0c.aka.ap-southeast-1.emqxsl.com', user: '', pass: '' }
  };

  function loadSavedConfig() {
    try {
      const raw = sessionStorage.getItem(STORAGE_KEY);
      if (!raw) return;
      const parsed = JSON.parse(raw);
      if (parsed && typeof parsed === 'object') {
        state.config.host = parsed.host || state.config.host;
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

  function emit() {
    const snapshot = {
      ...state,
      connected: Boolean(client && client.connected && state.brokerStatus === 'connected')
    };
    listeners.forEach(fn => {
      try { fn(snapshot); } catch (_) {}
    });
  }

  function setBadge(el, text, cls) {
    if (!el) return;
    el.textContent = text;
    el.className = 'badge-mqtt' + (cls ? ' ' + cls : '');
  }

  function renderTopbarBadges() {
    const brokerEl = document.getElementById('badgeBroker');
    const deviceEl = document.getElementById('badgeAlat');
    const isConn = Boolean(client && client.connected && state.brokerStatus === 'connected');

    if (state.brokerStatus === 'connecting') {
      setBadge(brokerEl, 'MQTT: Menghubungkan...', 'warn');
    } else if (state.brokerStatus === 'reconnecting') {
      setBadge(brokerEl, 'MQTT: Menyambung ulang...', 'warn');
    } else if (state.brokerStatus === 'error') {
      setBadge(brokerEl, 'MQTT: Gagal' + (state.brokerError ? ' (' + state.brokerError + ')' : ''), 'err');
    } else if (isConn) {
      setBadge(brokerEl, 'MQTT: Terhubung', 'ok');
    } else {
      setBadge(brokerEl, 'MQTT: Terputus', '');
    }

    if (!isConn) {
      setBadge(deviceEl, 'Alat: -', '');
    } else if (state.deviceOnline) {
      setBadge(deviceEl, 'Alat: Online', 'ok');
    } else {
      setBadge(deviceEl, 'Alat: Offline', 'err');
    }

    const btnConnect = document.getElementById('btnConnect');
    const btnDisconnect = document.getElementById('btnDisconnect');
    if (btnConnect && btnDisconnect) {
      const active = state.brokerStatus === 'connecting' || state.brokerStatus === 'reconnecting' || isConn;
      btnConnect.hidden = active;
      btnDisconnect.hidden = !active;
    }
  }

  function disconnect() {
    if (client) {
      try { client.end(true); } catch (_) {}
      client = null;
    }
    state.brokerStatus = 'disconnected';
    state.brokerError = '';
    state.deviceOnline = false;
    renderTopbarBadges();
    emit();
  }

  function connect(cfg) {
    const host = (cfg?.host || '').trim();
    const user = (cfg?.user || '').trim();
    const pass = cfg?.pass || '';
    if (!host || !user || !pass) return false;
    if (typeof window.mqtt === 'undefined') {
      state.brokerStatus = 'error';
      state.brokerError = 'library gagal dimuat';
      renderTopbarBadges();
      emit();
      return false;
    }

    saveConfig({ host, user, pass });
    disconnect();

    const url = 'wss://' + host + ':8084/mqtt';
    const clientId = 'web-irigasi-' + Math.random().toString(16).slice(2, 10);

    state.brokerStatus = 'connecting';
    state.brokerError = '';
    renderTopbarBadges();
    emit();

    client = window.mqtt.connect(url, {
      clientId,
      username: user,
      password: pass,
      clean: true,
      connectTimeout: 8000,
      reconnectPeriod: 5000
    });

    client.on('connect', () => {
      state.brokerStatus = 'connected';
      state.brokerError = '';
      renderTopbarBadges();
      client.subscribe([TOPIC_ONLINE, TOPIC_STATUS, TOPIC_ACK]);
      emit();
    });

    client.on('reconnect', () => {
      state.brokerStatus = 'reconnecting';
      renderTopbarBadges();
      emit();
    });

    client.on('error', (err) => {
      state.brokerStatus = 'error';
      state.brokerError = (err && err.message) ? err.message : 'auth';
      renderTopbarBadges();
      emit();
    });

    client.on('close', () => {
      if (state.brokerStatus === 'connected') {
        state.brokerStatus = 'disconnected';
      }
      state.deviceOnline = false;
      renderTopbarBadges();
      emit();
    });

    client.on('message', (topic, message) => {
      const text = message.toString();
      state.lastMessageAt = Date.now();
      if (topic === TOPIC_ONLINE) {
        state.deviceOnline = text.trim().toLowerCase() === 'online';
        renderTopbarBadges();
        emit();
      } else if (topic === TOPIC_STATUS) {
        try {
          const parsed = JSON.parse(text);
          state.lastStatus = parsed;
          emit();
        } catch (_) {}
      } else if (topic === TOPIC_ACK) {
        try {
          const ack = JSON.parse(text);
          state.lastAck = ack;
          emit();
        } catch (_) {}
      }
    });

    return true;
  }

  function publishCmd(payload) {
    if (!client || !client.connected) return false;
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
        });
      });
    }
    if (btnDisconnect) {
      btnDisconnect.addEventListener('click', disconnect);
    }
    renderTopbarBadges();
  }

  document.addEventListener('DOMContentLoaded', bindForm);

  window.IrrigationMqtt = {
    connect,
    disconnect,
    publishCmd,
    getState: () => ({ ...state, connected: Boolean(client && client.connected && state.brokerStatus === 'connected') }),
    subscribe: (fn) => {
      listeners.add(fn);
      return () => listeners.delete(fn);
    }
  };
})();
