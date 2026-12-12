<script>
  import { live } from '../lib/live.svelte.js';
  import { duration, num, ago, channelMHz } from '../lib/format.js';
  import Icon from '../lib/Icon.svelte';
  import Sparkline from '../lib/Sparkline.svelte';
  import NodeGrid from '../lib/NodeGrid.svelte';
  import { PATTERNS, setBlackout, setPattern, identify } from '../lib/overrides.js';
  import ScanModal from '../lib/ScanModal.svelte';
  let scanOpen = $state(false);

  const DURATIONS = [{ s: 30, label: '30 s' }, { s: 120, label: '2 min' }, { s: 600, label: '10 min' }, { s: 0, label: 'Until stopped' }];
  let duration_s = $state(120);
  let ov = $derived(live.gateway?.override);

  let g = $derived(live.gateway);
  let h = $derived(live.host);
  let r = $derived(live.rates);
  let activeUniverses = $derived(g ? g.universes.filter((u) => u.active).length : 0);
  let litNodes = $derived(live.nodes.filter((n) => /[1-9a-f]/.test(n.rgb)).length);
  let present = $derived(live.nodes.filter((n) => n.uplink?.presence === 'present').length);
  let absent = $derived(live.nodes.filter((n) => n.uplink?.presence === 'absent').length);
  let polled = $derived(live.nodes.some((n) => n.uplink));
  let unpolled = $derived(live.nodes.filter((n) => n.poll === false).length);

  function tempClass(t) {
    if (t == null) return 'text-slate-400';
    return t >= 75 ? 'text-rose-300' : t >= 65 ? 'text-amber-300' : 'text-emerald-300';
  }
</script>

<div class="mb-6 flex flex-wrap items-end justify-between gap-3">
  <div>
    <h1 class="text-2xl font-semibold tracking-tight">Dashboard</h1>
    <p class="mt-1 text-sm text-slate-400">
      {#if g}{g.num_nodes} nodes · {g.universes.length} universes · up {duration(g.uptime_s)}{:else}Waiting for the gateway…{/if}
    </p>
  </div>
  {#if g?.dry_run}<span class="chip bg-amber-400/15 text-amber-200">dry-run: radio disabled</span>{/if}
</div>

<!-- KPI tiles -->
<div class="grid grid-cols-2 gap-3 lg:grid-cols-4">
  <div class="card p-4">
    <div class="card-title flex items-center gap-1.5"><Icon name="layers" class="size-3.5" />sACN input</div>
    <div class="mt-2 text-2xl font-semibold tabular-nums">{num(r.sacn)}<span class="ml-1 text-sm font-normal text-slate-500">pkt/s</span></div>
    <div class="mt-1 text-xs text-slate-400">{activeUniverses}/{g?.universes.length ?? 0} universes receiving</div>
  </div>
  <div class="card p-4">
    <div class="card-title flex items-center gap-1.5"><Icon name="radio" class="size-3.5" />Radio</div>
    <div class="mt-2 text-2xl font-semibold tabular-nums">{num(r.packets)}<span class="ml-1 text-sm font-normal text-slate-500">pkt/s</span></div>
    <div class="mt-1 text-xs text-slate-400">
      {num(r.busy, 0)} % airtime{#if r.failed} · <span class="text-rose-300">{r.failed} failed</span>{/if}
    </div>
  </div>
  <div class="card p-4">
    <div class="card-title flex items-center gap-1.5"><Icon name="zap" class="size-3.5" />Latency DMX → air</div>
    <div class="mt-2 text-2xl font-semibold tabular-nums">{r.latencyMs != null ? num(r.latencyMs, 0) : '—'}<span class="ml-1 text-sm font-normal text-slate-500">ms</span></div>
    <div class="mt-1 text-xs text-slate-400">burst {r.burstMs != null ? num(r.burstMs, 1) + ' ms' : '—'} · {num(r.bursts, 1)}/s</div>
  </div>
  <div class="card p-4">
    <div class="card-title flex items-center gap-1.5"><Icon name="cpu" class="size-3.5" />Host</div>
    <div class="mt-2 text-2xl font-semibold tabular-nums {tempClass(h?.temp_c)}">{h?.temp_c != null ? num(h.temp_c, 0) + ' °C' : '—'}</div>
    <div class="mt-1 text-xs text-slate-400">load {h ? num(h.load1, 2) : '—'} · {h ? num(h.mem_avail_mb) : '—'} MB free</div>
  </div>
</div>

<div class="mt-3 grid gap-3 xl:grid-cols-3">
  <!-- Activity -->
  <div class="card p-5 xl:col-span-2">
    <div class="flex items-center justify-between">
      <div class="card-title">Activity · last 2 minutes</div>
      <div class="flex gap-3 text-[11px] text-slate-400">
        <span class="flex items-center gap-1.5"><span class="h-0.5 w-3 rounded bg-violet-400"></span>radio airtime %</span>
        <span class="flex items-center gap-1.5"><span class="h-0.5 w-3 rounded bg-cyan-400"></span>sACN pkt/s</span>
      </div>
    </div>
    <div class="relative mt-4">
      <Sparkline values={live.history.busy} max={100} color="#a78bfa" height={90} />
      <div class="absolute inset-0"><Sparkline values={live.history.sacn} color="#22d3ee" height={90} /></div>
    </div>
  </div>

  <!-- Radio -->
  <div class="card p-5">
    <div class="flex items-center justify-between">
      <div class="card-title">Radio link</div>
      <button class="btn-ghost !px-2.5 !py-1 text-xs" onclick={() => (scanOpen = true)} disabled={live.locked || !g || g.dry_run}><Icon name="radio" class="size-3.5" />Scan spectrum</button>
    </div>
    {#if g}
      <dl class="mt-4 grid grid-cols-2 gap-x-4 gap-y-3 text-sm">
        <div><dt class="text-xs text-slate-500">Chip</dt><dd class="font-medium">{g.radio.chip}</dd></div>
        <div><dt class="text-xs text-slate-500">Channel</dt><dd class="font-medium">{g.radio.channel} <span class="text-slate-500">· {channelMHz(g.radio.channel)} MHz</span></dd></div>
        <div><dt class="text-xs text-slate-500">Data rate</dt><dd class="font-medium">{g.radio.data_rate}</dd></div>
        <div><dt class="text-xs text-slate-500">PA level</dt><dd class="font-medium">{g.radio.pa_level}</dd></div>
        <div><dt class="text-xs text-slate-500">Repeats / SYNC</dt><dd class="font-medium">{g.radio.repeat_count} / {g.radio.sync_count}</dd></div>
        <div><dt class="text-xs text-slate-500">Packets sent</dt><dd class="font-medium tabular-nums">{num(g.counters.radio_tx)}</dd></div>
        <div class="col-span-2"><dt class="text-xs text-slate-500">Node polling</dt><dd class="font-medium" title={g.radio.poll_interval_ms ? `one node per poll, only after ${g.radio.poll_idle_ms} ms without DMX change` : 'radio.poll_interval_ms = 0'}>{#if g.radio.poll_interval_ms}
          every {g.radio.poll_interval_ms} ms while DMX is still
          {#if g.counters.poll_sent}<span class="block text-xs text-slate-500">{num(100 * g.counters.poll_ok / g.counters.poll_sent, 0)} % of the polls answered</span>{/if}
        {:else}<span class="text-slate-500">off</span>{/if}</dd></div>
      </dl>
    {/if}
  </div>
</div>

<!-- Show control -->
<div class="card mt-3 p-5">
  <div class="flex flex-wrap items-center justify-between gap-3">
    <div class="card-title flex items-center gap-1.5"><Icon name="sparkles" class="size-3.5" />Show control</div>
    <span class="text-xs text-slate-500">{#if live.locked}<span class="text-rose-200">Show mode: only the blackout is available.</span>{:else}Overrides suspend the DMX output; it comes back when they stop.{/if}</span>
  </div>
  <div class="mt-4 flex flex-wrap items-stretch gap-4">
    <button onclick={() => setBlackout(!ov?.blackout)} disabled={!g}
            class="flex min-w-40 flex-col items-start justify-center gap-1 rounded-2xl border px-5 py-3 text-left transition active:scale-[0.98]
                   {ov?.blackout ? 'border-rose-400/60 bg-rose-500/25 text-rose-50 shadow-[0_0_30px_-8px_rgb(244_63_94/0.7)]'
                                 : 'border-white/[0.08] bg-white/[0.03] text-slate-200 hover:bg-white/[0.07]'}">
      <span class="flex items-center gap-2 text-base font-semibold"><Icon name="power" class="size-5" />Blackout</span>
      <span class="text-xs opacity-70">{ov?.blackout ? 'ON — click to release' : 'all nodes off'}</span>
    </button>

    <div class="min-w-0 flex-1">
      <div class="mb-2 flex flex-wrap items-center gap-2">
        <span class="text-xs font-medium text-slate-400">Test pattern</span>
        <div class="seg ml-auto">
          {#each DURATIONS as d}<button class:on={duration_s === d.s} onclick={() => (duration_s = d.s)}>{d.label}</button>{/each}
        </div>
      </div>
      <div class="flex flex-wrap gap-2">
        {#each PATTERNS as p (p.name)}
          <button onclick={() => setPattern(p.name, duration_s)} disabled={!g || live.locked}
                  class="chip border py-1.5 transition {ov?.pattern === p.name ? 'border-violet-300/70 bg-violet-500/20 text-white' : 'border-white/[0.08] bg-white/[0.03] text-slate-300 hover:bg-white/[0.08]'}">
            <span class="size-3 rounded-full ring-1 ring-white/20 {p.swatch}"></span>{p.label}
          </button>
        {/each}
        {#if ov && ov.pattern !== 'off'}
          <button class="chip border border-rose-400/30 bg-rose-500/15 py-1.5 text-rose-100" onclick={() => setPattern('off', 0)}><Icon name="stop" class="size-3" />Stop</button>
        {/if}
      </div>
    </div>
  </div>
</div>

<!-- Universes -->
<div class="card mt-3 p-5">
  <div class="card-title">sACN universes</div>
  <div class="mt-3 grid gap-2 md:grid-cols-2 xl:grid-cols-4">
    {#each g?.universes ?? [] as u (u.id)}
      <div class="flex items-center gap-3 rounded-xl border border-white/[0.06] bg-ink-950/50 px-3.5 py-3">
        <span class="size-2.5 shrink-0 rounded-full {u.active ? 'bg-emerald-400 dot-live' : u.packets ? 'bg-amber-400' : 'bg-slate-600'}"></span>
        <div class="min-w-0 flex-1">
          <div class="flex items-baseline justify-between gap-2">
            <span class="truncate text-sm font-medium">{u.name || 'Universe ' + u.id}</span>
            <span class="font-mono text-xs text-slate-500">#{u.id}</span>
          </div>
          <div class="truncate text-xs text-slate-400">
            {#if u.active}{u.source} · {u.source_ip} · {num(live.universeFps[u.id] ?? 0, 0)} fps
            {:else if u.packets}lost · last {ago(u.last_rx_ms_ago)}
            {:else}no source yet{/if}
          </div>
        </div>
        <span class="chip bg-white/[0.04] text-slate-400">{u.nodes} nodes</span>
      </div>
    {/each}
  </div>
</div>

<!-- Nodes -->
<div class="card mt-3 p-5">
  <div class="mb-4 flex items-center justify-between">
    <div class="card-title">Nodes · as sent</div>
    <span class="text-xs text-slate-500"><span class="hidden sm:inline">Click a node to make it blink (10 s){' · '}</span>{litNodes}/{live.nodes.length} lit{#if polled}{' · '}<span class="text-emerald-300/90">{present} present</span>{#if absent}{' · '}<span class="text-rose-300">{absent} absent</span>{/if}{#if unpolled}{' · '}{unpolled} not polled{/if}{/if}</span>
  </div>
  <NodeGrid nodes={live.nodes} identified={ov?.identify ?? 0} onSelect={live.locked ? null : (a) => identify(a, 10)} />
</div>

<!-- Host -->
{#if h}
  <div class="card mt-3 p-5">
    <div class="card-title">System</div>
    <dl class="mt-3 grid grid-cols-2 gap-4 text-sm md:grid-cols-4">
      <div><dt class="text-xs text-slate-500">Board</dt><dd class="font-medium">{h.model || '—'}</dd></div>
      <div><dt class="text-xs text-slate-500">Hostname</dt><dd class="font-medium">{h.hostname}</dd></div>
      <div><dt class="text-xs text-slate-500">System uptime</dt><dd class="font-medium">{duration(h.uptime_s)}</dd></div>
      <div><dt class="text-xs text-slate-500">Network</dt><dd class="font-mono text-xs">{#each h.addresses ?? [] as a}<div>{a}</div>{/each}</dd></div>
    </dl>
  </div>
{/if}

{#if scanOpen}<ScanModal onClose={() => (scanOpen = false)} />{/if}
