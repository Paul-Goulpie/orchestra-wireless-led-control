export function duration(s) {
  if (s == null) return '—';
  s = Math.floor(s);
  const d = Math.floor(s / 86400), h = Math.floor((s % 86400) / 3600),
        m = Math.floor((s % 3600) / 60), sec = s % 60;
  if (d) return `${d}d ${h}h ${m}m`;
  if (h) return `${h}h ${String(m).padStart(2, '0')}m`;
  if (m) return `${m}m ${String(sec).padStart(2, '0')}s`;
  return `${sec}s`;
}

export function num(v, digits = 0) {
  if (v == null || Number.isNaN(v)) return '—';
  return v.toLocaleString('en-US', { minimumFractionDigits: digits, maximumFractionDigits: digits });
}

export function ago(ms) {
  if (ms == null) return 'never';
  if (ms < 1500) return 'now';
  return `${duration(ms / 1000)} ago`;
}

export function clock(t) {
  const d = new Date(t);
  return d.toLocaleTimeString('en-GB', { hour12: false }) + '.' + String(d.getMilliseconds()).padStart(3, '0');
}

// RF channel n is at 2400 + n MHz
export const channelMHz = (ch) => 2400 + Number(ch || 0);

// "ff0000..." -> [[255,0,0], ...]
export function hexToLeds(hex) {
  const leds = [];
  for (let i = 0; i + 6 <= hex.length; i += 6)
    leds.push([parseInt(hex.slice(i, i + 2), 16), parseInt(hex.slice(i + 2, i + 4), 16),
               parseInt(hex.slice(i + 4, i + 6), 16)]);
  return leds;
}
