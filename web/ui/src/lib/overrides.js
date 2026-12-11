// Override actions shared by the dashboard and the banner
import { api } from './api.js';
import { toast } from './toast.svelte.js';

export const PATTERNS = [
  { name: 'white', label: 'White', swatch: 'bg-white' },
  { name: 'red', label: 'Red', swatch: 'bg-red-500' },
  { name: 'green', label: 'Green', swatch: 'bg-green-500' },
  { name: 'blue', label: 'Blue', swatch: 'bg-blue-500' },
  { name: 'rainbow', label: 'Rainbow', swatch: 'bg-[conic-gradient(red,yellow,lime,cyan,blue,magenta,red)]' },
  { name: 'chase', label: 'Chase', swatch: 'bg-[linear-gradient(90deg,#fff_0_20%,#334155_20%)]' },
  { name: 'address', label: 'Address', swatch: 'bg-[linear-gradient(90deg,#22c55e_0_33%,#7f1d1d_33%_66%,#22c55e_66%)]' },
];

async function run(fn, okMsg) {
  try {
    await fn();
    if (okMsg) toast(okMsg, 'ok', 2500);
  } catch (e) {
    toast(e.message, 'error');
  }
}

export const setBlackout = (on) => run(() => api.blackout(on), on ? 'Blackout on' : 'Blackout off — DMX restored');
export const setPattern = (name, seconds) =>
  run(() => api.pattern(name, seconds), name === 'off' ? 'Test pattern stopped — DMX restored' : null);
export const identify = (address, seconds = 10) => run(() => api.identify(address, seconds));
export const stopIdentify = () => run(() => api.identify(0, 0));
