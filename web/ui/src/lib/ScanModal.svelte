<script>
  // Radio spectrum scan: several passes accumulated, bar per channel,
  // Wi-Fi channels 1/6/11 drawn underneath, quietest channel suggested.
  import { api } from './api.js';
  import { live } from './live.svelte.js';
  import { toast } from './toast.svelte.js';
  import { channelMHz } from './format.js';
  import Icon from './Icon.svelte';

  // onPick(channel): offer "Use channel N" (configuration page)
  let { onClose, onPick = null, selected = null } = $props();

  const N = 126;
  const ISM_MAX = 83;                    // 2483 MHz: end of the 2.4 GHz ISM band
  const WIFI = [1, 6, 11].map((c) => ({ c, mid: 5 * c + 7 }));   // centre 2407+5c MHz
  const PASSES = 6, PASS_MS = 1000, GAP_MS = 400;

  let hits = $state(new Array(N).fill(0));
  let sweeps = $state(0);
  let pass = $state(0);
  let running = $state(false);
  let hover = $state(null);
  let stop = false;

  let current = $derived(live.gateway?.radio?.channel ?? null);
  let pct = $derived(hits.map((h) => (sweeps ? (100 * h) / sweeps : 0)));
  let peak = $derived(Math.max(5, ...pct));

  // activity within ±3 channels, weighted towards the centre
  const busy = (c) => { let s = 0; for (let d = -3; d <= 3; d++) s += (pct[c + d] ?? 0) * (4 - Math.abs(d)); return s; };
  // quietest channel inside the ISM band, distance to Wi-Fi centres as a
  // tie-break
  let best = $derived.by(() => {
    if (!sweeps) return null;
    let bestCh = null, bestScore = Infinity;
    for (let c = 2; c <= ISM_MAX - 2; c++) {
      const wifi = Math.min(...WIFI.map((w) => Math.abs(c - w.mid)));
      const score = busy(c) * 10 - Math.min(wifi, 15);
      if (score < bestScore) { bestScore = score; bestCh = c; }
    }
    return bestCh;
  });
  // keep the current channel when it is about as quiet as the best
  let keepCurrent = $derived(sweeps && current !== null && current <= ISM_MAX && best !== null &&
                             Math.max(...pct.slice(Math.max(0, current - 2), current + 3)) < 5);

  async function run() {
    running = true; stop = false;
    hits = new Array(N).fill(0); sweeps = 0;
    try {
      for (pass = 1; pass <= PASSES && !stop; pass++) {
        const r = await api.scan(PASS_MS);
        hits = hits.map((h, i) => h + r.hits[i]);
        sweeps += r.sweeps;
        if (pass < PASSES) await new Promise((res) => setTimeout(res, GAP_MS));
      }
    } catch (e) {
      toast('Scan failed: ' + e.message, 'error');
    } finally {
      running = false;
    }
  }

  const W = 630, H = 170, BW = W / N;
  const y = (p) => H - (H - 8) * Math.min(1, p / peak);
  const color = (p) => (p >= 20 ? '#f43f5e' : p >= 5 ? '#f59e0b' : p > 0 ? '#a78bfa' : '#334155');
</script>

<div class="fixed inset-0 z-50 grid place-items-center bg-black/60 p-4 backdrop-blur-sm" role="presentation"
     onclick={(e) => e.target === e.currentTarget && !running && onClose()}>
  <div class="card w-full max-w-3xl p-6">
    <div class="flex items-start justify-between gap-4">
      <div>
        <h2 class="flex items-center gap-2 text-lg font-semibold"><Icon name="radio" class="size-5 text-violet-300" />Radio spectrum</h2>
        <p class="mt-1 text-sm text-slate-400">
          The gateway listens on the 126 channels and counts carriers stronger than −64 dBm.
          LED updates pause for ~1 s per pass ({PASSES} passes); the LEDs stay on.
        </p>
      </div>
      <button class="btn-ghost !p-2" onclick={onClose} disabled={running} aria-label="Close"><Icon name="x" /></button>
    </div>

    <div class="mt-5 overflow-x-auto">
      <svg viewBox="0 0 {W} {H + 34}" class="w-full min-w-[560px]" role="img" aria-label="Activity per channel"
           onmouseleave={() => (hover = null)}>
        <!-- Wi-Fi channels (22 MHz wide) -->
        {#each WIFI as w}
          <rect x={(w.mid - 11) * BW} y="0" width={22 * BW} height={H} rx="6" fill="#38bdf8" opacity="0.06" />
          <text x={w.mid * BW} y="12" text-anchor="middle" class="fill-sky-300/60 text-[9px]">Wi-Fi {w.c}</text>
        {/each}
        <rect x={(ISM_MAX + 1) * BW} y="0" width={(N - ISM_MAX - 1) * BW} height={H} fill="#f43f5e" opacity="0.05" />
        <text x={(ISM_MAX + 1 + (N - ISM_MAX) / 2) * BW} y="12" text-anchor="middle" class="fill-rose-300/60 text-[9px]">outside the ISM band</text>
        {#each pct as p, c}
          <rect role="presentation" x={c * BW + 0.6} y={sweeps ? y(p) : H - 2} width={BW - 1.2} height={sweeps ? H - y(p) + 0.01 : 2}
                rx="1.2" fill={color(p)} opacity={hover === null || hover === c ? 1 : 0.55}
                onmouseenter={() => (hover = c)} />
        {/each}
        {#if current !== null}
          <line x1={(current + 0.5) * BW} x2={(current + 0.5) * BW} y1="16" y2={H} stroke="#a78bfa" stroke-dasharray="3 3" />
          <text x={(current + 0.5) * BW} y={H + 30} text-anchor="middle" class="fill-violet-300 text-[9.5px]">current {current}</text>
        {/if}
        {#if best !== null && !keepCurrent}
          <line x1={(best + 0.5) * BW} x2={(best + 0.5) * BW} y1="16" y2={H} stroke="#34d399" stroke-dasharray="3 3" />
        {/if}
        {#each [0, 25, 50, 75, 100, 125] as t}
          <text x={(t + 0.5) * BW} y={H + 14} text-anchor={t === 125 ? 'end' : 'middle'} class="fill-slate-500 text-[9px]">{t}</text>
        {/each}
      </svg>
    </div>

    <div class="mt-3 flex min-h-6 flex-wrap items-center gap-x-5 gap-y-1 text-xs text-slate-400">
      {#if hover !== null}
        <span>Channel <b class="text-slate-200">{hover}</b> · {channelMHz(hover)} MHz · {pct[hover].toFixed(1)} % of sweeps</span>
      {:else if running}
        <span>Pass {pass}/{PASSES} · {sweeps} sweeps…</span>
      {:else if sweeps}
        <span>{sweeps} sweeps · hover a bar for details</span>
      {:else}
        <span>Hover a bar for details once the scan has run.</span>
      {/if}
      <span class="ml-auto flex items-center gap-3">
        <span class="flex items-center gap-1"><span class="size-2 rounded-sm bg-violet-400"></span>&lt; 5 %</span>
        <span class="flex items-center gap-1"><span class="size-2 rounded-sm bg-amber-500"></span>5–20 %</span>
        <span class="flex items-center gap-1"><span class="size-2 rounded-sm bg-rose-500"></span>busy</span>
      </span>
    </div>

    {#if keepCurrent && !running}
      <div class="mt-4 flex flex-wrap items-center gap-3 rounded-xl bg-emerald-400/10 px-4 py-3 text-sm text-emerald-100">
        <Icon name="check" class="size-4" />
        <span>The current channel <b>{current}</b> is clear (under 5 % on channels {current - 2}–{current + 2}): no need to change.</span>
      </div>
    {:else if best !== null && !running}
      <div class="mt-4 flex flex-wrap items-center gap-3 rounded-xl bg-amber-400/10 px-4 py-3 text-sm text-amber-100">
        <Icon name="check" class="size-4" />
        <span>Quietest channel: <b>{best}</b> ({channelMHz(best)} MHz){#if current !== null} · current {current}: {pct[current].toFixed(1)} % busy{/if}</span>
        {#if onPick && best !== selected}
          <button class="btn-ghost ml-auto !py-1 text-xs" onclick={() => { onPick(best); onClose(); }}>Use channel {best} in the draft</button>
        {/if}
      </div>
    {/if}
    <p class="mt-3 text-[11px] text-slate-500">
      A scan sees what is on air now: run it in the venue, with the Wi-Fi and phones in use. Nodes with
      firmware ≥ 2.7 follow a channel change; the Survey measures how well each channel actually reaches them.
    </p>

    <div class="mt-5 flex justify-end gap-2">
      {#if running}
        <button class="btn-ghost" onclick={() => (stop = true)}><Icon name="stop" />Stop after this pass</button>
      {:else}
        <button class="btn-primary" onclick={run} disabled={!live.online || live.gateway?.dry_run}><Icon name="radio" />{sweeps ? 'Scan again' : 'Start scan'}</button>
      {/if}
    </div>
  </div>
</div>
