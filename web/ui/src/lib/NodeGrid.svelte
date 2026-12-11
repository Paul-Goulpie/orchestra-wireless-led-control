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
</script>

<div class="grid grid-cols-[repeat(auto-fill,minmax(5.25rem,1fr))] gap-2">
  {#each nodes as n (n.address)}
    {@const leds = hexToLeds(n.rgb)}
    {@const on = lit(leds)}
    <button type="button" disabled={!onSelect} onclick={() => onSelect?.(n.address)}
         class="group relative rounded-xl border bg-ink-950/60 p-2 text-left transition enabled:hover:border-white/25 enabled:cursor-pointer
                {identified === n.address ? 'border-white/70 ring-2 ring-white/40 animate-pulse' : n.overridden ? 'border-amber-400/30' : 'border-white/[0.06]'}"
         style={on ? `box-shadow: 0 0 22px -6px ${glow(leds)}` : ''}
         title="{n.name || 'node'} · address {n.address} · universe {n.universe_id} · DMX {n.dmx_start}–{n.dmx_start + n.num_leds * 3 - 1} · last TX {ago(n.last_tx_ms_ago)}{onSelect ? ' · click to identify' : ''}">
      <div class="flex items-baseline justify-between">
        <span class="font-mono text-[11px] font-semibold {on ? 'text-slate-100' : 'text-slate-500'}">#{n.address}</span>
        <span class="text-[9px] text-slate-600">U{n.universe_id}</span>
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
