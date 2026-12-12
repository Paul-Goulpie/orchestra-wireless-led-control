// Small fetch wrapper for the orchgateway-web API.

export class ApiError extends Error {
  constructor(status, message) {
    super(message);
    this.status = status;
  }
}

let onUnauthorized = () => {};
export function setUnauthorizedHandler(fn) { onUnauthorized = fn; }

async function request(method, url, body) {
  const opts = { method, headers: {} };
  if (body !== undefined) {
    opts.headers['Content-Type'] = 'application/json';
    opts.body = JSON.stringify(body);
  }
  const res = await fetch(url, opts);
  let data = null;
  const text = await res.text();
  try { data = text ? JSON.parse(text) : null; } catch { data = null; }
  if (!res.ok) {
    if (res.status === 401 && !url.startsWith('/api/login')) onUnauthorized();
    throw new ApiError(res.status, data?.error || `${res.status} ${res.statusText}`);
  }
  return data;
}

export const api = {
  session: () => request('GET', '/api/session'),
  login: (password) => request('POST', '/api/login', { password }),
  setup: (password) => request('POST', '/api/setup', { password }),
  logout: () => request('POST', '/api/logout', {}),
  changePassword: (current, next) => request('POST', '/api/password', { current, new: next }),
  config: () => request('GET', '/api/config'),
  validate: (text) => request('POST', '/api/config/validate', { text }),
  apply: (text) => request('POST', '/api/config/apply', { text }),
  reload: () => request('POST', '/api/config/reload', {}),
  identify: (address, seconds) => request('POST', '/api/identify', { address, seconds }),
  blackout: (on) => request('POST', '/api/blackout', { on }),
  pattern: (name, seconds) => request('POST', '/api/pattern', { name, seconds }),
  lock: (on, password = '') => request('POST', '/api/lock', { on, password }),
  scan: (duration_ms) => request('POST', '/api/radio/scan', { duration_ms }),
  radioConfirm: () => request('POST', '/api/radio/confirm', {}),
  radioRevert: () => request('POST', '/api/radio/revert', {}),
  survey: () => request('GET', '/api/radio/survey'),
  surveyStart: (params) => request('POST', '/api/radio/survey/start', params),
  surveyCancel: () => request('POST', '/api/radio/survey/cancel', {}),
  history: () => request('GET', '/api/history'),
  historyEntry: (id) => request('GET', `/api/history/${id}`),
  logs: (lines = 1000) => request('GET', `/api/logs?lines=${lines}`),
};
