// Small HTTP + WebSocket client for the ESP32.

export async function getJson(path) {
  const r = await fetch(path, { cache: "no-store" });
  if (!r.ok) throw new Error(`${path}: HTTP ${r.status}`);
  return r.json();
}

export async function postJson(path, body) {
  const r = await fetch(path, {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: body === undefined ? "{}" : JSON.stringify(body),
  });
  let data = null;
  try { data = await r.json(); } catch { /* empty */ }
  if (!r.ok || (data && data.ok === false)) {
    throw new Error((data && data.error) || `${path}: HTTP ${r.status}`);
  }
  return data;
}

export async function postRaw(path, text) {
  const r = await fetch(path, { method: "POST", headers: { "Content-Type": "application/json" }, body: text });
  let data = null;
  try { data = await r.json(); } catch { /* empty */ }
  if (!r.ok || (data && data.ok === false)) throw new Error((data && data.error) || `HTTP ${r.status}`);
  return data;
}

export async function del(path) {
  const r = await fetch(path, { method: "DELETE" });
  if (!r.ok) throw new Error(`HTTP ${r.status}`);
}

// Live status over WebSocket with automatic reconnect and HTTP polling fallback.
export class Live {
  constructor(onStatus, onConn) {
    this.onStatus = onStatus;
    this.onConn = onConn || (() => {});
    this.ws = null;
    this.connected = false;
    this.lastMsg = 0;
    this.pollTimer = null;
  }

  start() {
    this.open();
    // watchdog: reconnect if nothing arrives for 3 s, poll meanwhile
    setInterval(() => {
      if (Date.now() - this.lastMsg > 3000) {
        this.setConn(false);
        this.poll();
        if (!this.ws || this.ws.readyState > 1) this.open();
      }
    }, 1500);
  }

  open() {
    try {
      const proto = location.protocol === "https:" ? "wss" : "ws";
      const ws = new WebSocket(`${proto}://${location.host}/ws`);
      this.ws = ws;
      ws.onmessage = (ev) => {
        let msg;
        try { msg = JSON.parse(ev.data); } catch { return; }
        this.lastMsg = Date.now();
        this.setConn(true);
        if (msg.t === "st") this.onStatus(msg);
      };
      ws.onclose = () => { this.setConn(false); };
      ws.onerror = () => { try { ws.close(); } catch { /* ignore */ } };
    } catch { /* ignore */ }
  }

  async poll() {
    try {
      const st = await getJson("/api/status");
      if (st && st.t === "st") { this.lastMsg = Date.now() - 1000; this.onStatus(st); }
    } catch { /* offline */ }
  }

  setConn(v) {
    if (v !== this.connected) { this.connected = v; this.onConn(v); }
  }

  send(obj) {
    if (this.ws && this.ws.readyState === 1) {
      this.ws.send(JSON.stringify(obj));
      return true;
    }
    return false;
  }
}
