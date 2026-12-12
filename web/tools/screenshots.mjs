// Capture the web UI screenshots of the documentation from a running demo
// server, with headless Chrome driven over the DevTools protocol.
// Normally run by tools/screenshots.sh (make screenshots):
//   node --experimental-websocket screenshots.mjs <base-url> <password-file> <out-dir>
import { spawn } from 'node:child_process';
import { readFileSync, writeFileSync } from 'node:fs';

const [BASE, PWFILE, OUT] = process.argv.slice(2);
const PW = readFileSync(PWFILE, 'utf8').trim();
const PORT = 9333;
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const chrome = spawn('google-chrome', ['--headless=new', `--remote-debugging-port=${PORT}`,
  `--user-data-dir=${OUT}/.profile`, '--no-first-run', '--hide-scrollbars', '--window-size=1440,900', 'about:blank'],
  { stdio: 'ignore' });

let page;
for (let i = 0; i < 50 && !page; i++) {
  try { page = (await (await fetch(`http://127.0.0.1:${PORT}/json/list`)).json()).find((t) => t.type === 'page'); }
  catch { await sleep(200); }
}
const ws = new WebSocket(page.webSocketDebuggerUrl);
await new Promise((r) => ws.addEventListener('open', r));
let n = 0; const pending = new Map();
ws.addEventListener('message', (e) => {
  const m = JSON.parse(e.data);
  if (m.id && pending.has(m.id)) { const p = pending.get(m.id); pending.delete(m.id); m.error ? p.rej(new Error(JSON.stringify(m.error))) : p.res(m.result); }
});
const cmd = (method, params = {}) => new Promise((res, rej) => { const id = ++n; pending.set(id, { res, rej }); ws.send(JSON.stringify({ id, method, params })); });
const js = async (expression) => (await cmd('Runtime.evaluate', { expression, awaitPromise: true, returnByValue: true })).result?.value;
const size = (width, height, deviceScaleFactor = 1, mobile = false) => cmd('Emulation.setDeviceMetricsOverride', { width, height, deviceScaleFactor, mobile });
const go = async (path, wait = 2500) => { await cmd('Page.navigate', { url: BASE + path }); await sleep(300); await cmd('Page.reload', { ignoreCache: true }); await sleep(wait); };
async function shot(name, full = false, height = 0) {
  const p = { format: 'png' };
  if (height) p.clip = { x: 0, y: 0, width: 1440, height, scale: 1 };
  if (full) {
    const h = await js('document.documentElement.scrollHeight'), w = await js('document.documentElement.clientWidth');
    Object.assign(p, { captureBeyondViewport: true, clip: { x: 0, y: 0, width: w, height: h, scale: 1 } });
  }
  writeFileSync(`${OUT}/${name}.png`, Buffer.from((await cmd('Page.captureScreenshot', p)).data, 'base64'));
  console.log('saved', name);
}
const click = (text) => js(`(() => { const b=[...document.querySelectorAll('button,a')].find(e=>e.textContent.trim().includes(${JSON.stringify(text)})); if(!b) return 'missing'; b.click(); return 'ok'; })()`);
const post = (url, body) => js(`fetch(${JSON.stringify(url)},{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(${JSON.stringify(body)})}).then(r=>r.status)`);

try {
  await cmd('Page.enable');
  await size(1440, 900);
  await go('/', 2000); await shot('login');
  console.log('login', await post('/api/login', { password: PW }));
  await go('/#/dashboard', 80000); await shot('dashboard', true);

  await post('/api/pattern', { name: 'rainbow', seconds: 120 });
  await post('/api/identify', { address: 7, seconds: 60 });
  await sleep(2500);
  for (let i = 0; i < 40 && await js(String.raw`/RADIO\s*0\s*pkt/i.test(document.body.innerText)`); i++) await sleep(500);
  await shot('show-control');
  await post('/api/pattern', { name: 'off', seconds: 0 }); await post('/api/identify', { address: 0, seconds: 0 });

  await go('/#/config', 3000); await shot('config');
  console.log('history', await click('History')); await sleep(2000); await shot('history');
  await go('/#/config', 3000);
  console.log('scan', await click('Scan')); await sleep(800);
  console.log('start', await click('Start scan')); await sleep(10000);
  await js("document.querySelectorAll('svg rect')[34]?.dispatchEvent(new MouseEvent('mouseenter'))");
  await sleep(400); await shot('scan');

  // Radio survey: matrix channel x rate x PA level, recommendation
  await size(1440, 1180); await go('/#/config', 3000);
  console.log('survey', await click('Survey')); await sleep(800);
  console.log('start', await click('Start survey'));
  for (let i = 0; i < 60 && !(await js("document.body.innerText.includes('Recommended:')")); i++) await sleep(500);
  await js("document.querySelectorAll('tr[data-rec=\"1\"] div[role=presentation]')[2]?.dispatchEvent(new MouseEvent('mouseenter'))");
  await sleep(400); await shot('survey'); await size(1440, 900);

  // Radio channel change on trial: banner with presence and countdown
  console.log('trial', await js(`fetch('/api/config').then(r=>r.json()).then(c=>{const j=JSON.parse(c.text); j.radio.channel=40;
    return fetch('/api/config/apply',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({text:JSON.stringify(j,null,2)})})}).then(r=>r.json()).then(r=>r.messages.join(' '))`));
  await go('/#/dashboard', 6000); await shot('radio-trial', false, 330);
  console.log('revert', await post('/api/radio/revert', {})); await sleep(1500);

  await go('/#/logs', 3000); await shot('logs');
  console.log('lock', await post('/api/lock', { on: true }));
  await go('/#/config', 3000); await shot('show-mode');
  console.log('unlock', await post('/api/lock', { on: false, password: PW }));

  await size(390, 844, 2, true);
  await go('/#/dashboard', 4000); await shot('mobile');
} finally {
  ws.close(); chrome.kill();
}
