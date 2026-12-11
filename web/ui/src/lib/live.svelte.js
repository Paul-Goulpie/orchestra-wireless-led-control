// Live state fed by the /api/live Server-Sent Events stream: gateway status
// (1 Hz, with rates computed from cumulative counters), node colours (4 Hz)
// and configuration change notifications.

const HISTORY = 120; // samples kept for the sparklines (2 minutes)

export const live = $state({
  connected: false,      // SSE stream open
  online: false,         // gateway answering on D-Bus
  error: '',
  gateway: null,         // GetStatus document
  host: null,
  nodes: [],
  rates: {},             // per second / averages over the last sample
  universeFps: {},       // universe id -> packets/s
  history: { busy: [], sacn: [], latency: [] },
  configGeneration: null,
  configEvents: 0,       // incremented on each ConfigChanged
  locked: false,         // show mode (web server setting)
});

let source = null;
let prev = null;
let retry = null;

function push(arr, v) {
  arr.push(v);
  if (arr.length > HISTORY) arr.shift();
}

function onStatus(st) {
  live.online = st.online;
  live.error = st.error || '';
  live.host = st.host;
  live.locked = !!st.locked;
  if (!st.online) return;
  const g = st.gateway;
  live.gateway = g;
  if (live.configGeneration === null) live.configGeneration = g.config_generation;

  if (prev && st.t > prev.t) {
    const dt = (st.t - prev.t) / 1000;
    const c = g.counters, p = prev.c;
    const d = (k) => Math.max(0, c[k] - p[k]);
    const bursts = d('bursts');
    const lat = d('latency_samples');
    live.rates = {
      sacn: d('sacn_rx') / dt,
      radioTx: d('radio_tx') / dt,
      packets: d('burst_packets') / dt,
      bursts: bursts / dt,
      burstMs: bursts ? d('burst_time_us') / bursts / 1000 : null,
      busy: Math.min(100, d('burst_time_us') / 1e6 / dt * 100),
      latencyMs: lat ? d('latency_total_us') / lat / 1000 : null,
      failed: d('radio_tx_failed'),
    };
    const fps = {};
    for (const u of g.universes) {
      const pu = prev.u[u.id];
      fps[u.id] = pu != null ? Math.max(0, u.packets - pu) / dt : 0;
    }
    live.universeFps = fps;
    push(live.history.busy, live.rates.busy);
    push(live.history.sacn, live.rates.sacn);
    push(live.history.latency, live.rates.latencyMs ?? 0);
  }
  prev = { t: st.t, c: { ...g.counters },
           u: Object.fromEntries(g.universes.map((u) => [u.id, u.packets])) };
}

export function startLive(onAuthLost) {
  stopLive();
  source = new EventSource('/api/live');
  source.onopen = () => { live.connected = true; };
  source.addEventListener('status', (e) => onStatus(JSON.parse(e.data)));
  source.addEventListener('nodes', (e) => { live.nodes = JSON.parse(e.data); });
  source.addEventListener('config', (e) => {
    live.configGeneration = JSON.parse(e.data).generation;
    live.configEvents++;
  });
  source.onerror = async () => {
    live.connected = false;
    source?.close();
    source = null;
    // Session expired? Otherwise the web service restarted: retry.
    try {
      const s = await fetch('/api/session').then((r) => r.json());
      if (!s.authenticated) { onAuthLost?.(); return; }
    } catch { /* server down */ }
    retry = setTimeout(() => startLive(onAuthLost), 2000);
  };
}

export function stopLive() {
  clearTimeout(retry);
  source?.close();
  source = null;
  prev = null;
  live.connected = false;
}
