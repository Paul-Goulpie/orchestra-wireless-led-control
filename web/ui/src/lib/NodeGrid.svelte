<script>
  import { hexToLeds, ago } from './format.js';
  // onSelect(address): tile clicked (identify); `identified`: address blinking
  let { nodes = [], onSelect = null, identified = 0 } = $props();

  function glow(leds) {
    if (!leds.length) return 'transparent';
    let r = 0, g = 0, b = 0;
    for (const [lr, lg, lb] of leds) { r += lr; g += lg; b += lb; }
    const n = leds.length;
    return `rgb(${Math.round(r / n)} ${Math.round(g / n)} ${Math.round(b / n)})`;
  }
  function lit(leds) { return leds.some(([r, g, b]) => r + g + b > 24); }

  // Presence from the gateway polls (null: polling off or not polled yet)
  const DOT = { present: 'bg-emerald-400 shadow-[0_0_6px_rgb(52_211_153/0.8)]', absent: 'bg-rose-500', pending: 'bg-slate-600' };
  function presence(u) {
    if (!u) return '';
    if (u.off) return ' · presence not checked (poll: false)';
    if (u.presence === 'present')
      return ` · present, firmware ${u.firmware}, seen ${ago(u.seen_ms_ago)}` +
             (u.loss_pct != null ? `, ${u.loss_pct} % frames lost` : '');
    if (u.presence === 'absent')
      return ` · no reply to the last ${u.miss_streak} polls (off, out of range or firmware < 2.6)` +
             (u.replies ? `, last seen ${ago(u.seen_ms_ago)}` : '');
    return ' · presence: waiting for a poll';
  }
</script>

<div class="grid grid-cols-[repeat(auto-fill,minmax(5.25rem,1fr))] gap-2">
  {#each nodes as n (n.address)}
    {@const leds = hexToLeds(n.rgb)}
    {@const on = lit(leds)}
    <button type="button" disabled={!onSelect} onclick={() => onSelect?.(n.address)}
         class="group relative rounded-xl border bg-ink-950/60 p-2 text-left transition enabled:hover:border-white/25 enabled:cursor-pointer
                {identified === n.address ? 'border-white/70 ring-2 ring-white/40 animate-pulse' : n.overridden ? 'border-amber-400/30' : n.uplink?.presence === 'absent' ? 'border-rose-500/30' : 'border-white/[0.06]'}"
         style={on ? `box-shadow: 0 0 22px -6px ${glow(leds)}` : ''}
         title="{n.name || 'node'} · address {n.address} · universe {n.universe_id} · DMX {n.dmx_start}–{n.dmx_start + n.num_leds * 3 - 1} · last TX {ago(n.last_tx_ms_ago)}{presence(n.poll === false ? { off: true } : n.uplink)}{onSelect ? ' · click to identify' : ''}">
      <div class="flex items-baseline justify-between">
        <span class="font-mono text-[11px] font-semibold {on ? 'text-slate-100' : 'text-slate-500'}">#{n.address}</span>
        <span class="flex items-center gap-1 text-[9px] text-slate-600">U{n.universe_id}
          {#if n.poll === false}<span class="size-1.5 rounded-full border border-slate-600" data-presence="off"></span>
          {:else if n.uplink}<span class="size-1.5 rounded-full {DOT[n.uplink.presence] ?? DOT.pending}" data-presence={n.uplink.presence}></span>{/if}</span>
      </div>
      <div class="mt-1.5 flex gap-[2px]">
        {#each leds as [r, g, b], i (i)}
          <span class="h-3 flex-1 rounded-[2px]"
                style="background: rgb({r} {g} {b}); {r + g + b > 24 ? `box-shadow: 0 0 6px rgb(${r} ${g} ${b} / 0.8)` : 'background: rgb(255 255 255 / 0.05)'}"></span>
        {/each}
      </div>
      <div class="mt-1 truncate text-[9.5px] text-slate-500">{n.name}</div>
    </button>
  {/each}
</div>
