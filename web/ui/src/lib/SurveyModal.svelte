<script>
  // Radio survey: the gateway measures every node on a few channels, at each
  // data rate and PA level, and recommends the fastest setting that keeps a
  // safety margin. "Use in the draft" fills the configuration form; applying
  // it then goes through the usual 30 s radio trial.
  import { onMount, onDestroy } from 'svelte';
  import { api } from './api.js';
  import { live } from './live.svelte.js';
  import { toast } from './toast.svelte.js';
  import Icon from './Icon.svelte';

  let { onClose, onPick = null } = $props();

  const RATES = ['250kbps', '1mbps', '2mbps'];
  const LEVELS = ['min', 'low', 'high', 'max'];

  let rates = $state({ '250kbps': true, '1mbps': true, '2mbps': true });
  let packets = $state(200);
  let margin = $state(12);
  let doc = $state(null);
  let hover = $state(null);
  let timer = null;

  let running = $derived(doc?.state === 'running' || doc?.state === 'starting');
  let finished = $derived(doc?.state === 'done' || doc?.state === 'cancelled');
  let rec = $derived(doc?.recommendation ?? null);
  let pct = $derived(doc?.progress?.total ? (100 * doc.progress.done) / doc.progress.total : 0);

  // rows: one per channel x data rate, cells per PA level
  let rows = $derived.by(() => {
    if (!doc?.points?.length) return [];
    const map = new Map();
    for (const p of doc.points) {
      const k = `${p.channel}/${p.data_rate}`;
      if (!map.has(k)) map.set(k, { channel: p.channel, rate: p.data_rate, cells: {}, sum: null });
      map.get(k).cells[p.pa_level] = p;
    }
    for (const s of doc.summary ?? []) {
      const r = map.get(`${s.channel}/${s.data_rate}`);
      if (r) r.sum = s;
    }
    return [...map.values()].sort((a, b) => a.channel - b.channel || RATES.indexOf(a.rate) - RATES.indexOf(b.rate));
  });

  const isRec = (r) => rec && rec.channel === r.channel && rec.data_rate === r.rate;
  const target = () => doc?.params?.target_pct ?? 99;
  const cellClass = (p) => !p ? 'bg-white/[0.02] text-slate-600'
    : p.pass ? 'bg-emerald-400/20 text-emerald-100'
    : p.worst_pct >= 90 ? 'bg-amber-400/20 text-amber-100'
    : 'bg-rose-500/20 text-rose-100';
  const weakest = (p) => (p?.nodes ?? [])
    .map((n) => ({ a: n.address, v: n.rx == null ? null : (100 * n.rx) / p.sent }))
    .sort((x, y) => (x.v ?? -1) - (y.v ?? -1)).slice(0, 4);

  async function refresh() {
    try {
      doc = await api.survey();
    } catch (e) {
      if (e.status !== 401) doc = { state: 'error', message: e.message };
    }
    clearTimeout(timer);
    if (running) timer = setTimeout(refresh, 700);
  }

  async function start() {
    const data_rates = RATES.filter((r) => rates[r]);
    if (!data_rates.length) { toast('Pick at least one data rate', 'error'); return; }
    try {
      await api.surveyStart({ data_rates, packets: +packets, margin_db: +margin });
      doc = { state: 'starting', message: 'starting', progress: { done: 0, total: 0 } };
      setTimeout(refresh, 400);
    } catch (e) {
      toast('Survey: ' + e.message, 'error');
    }
  }

  async function cancel() {
    try { await api.surveyCancel(); } catch (e) { toast(e.message, 'error'); }
  }

  function use() {
    onPick?.({ channel: rec.channel, data_rate: rec.data_rate, pa_level: rec.pa_level, repeat_count: rec.repeat_count });
    toast(`Draft: channel ${rec.channel}, ${rec.data_rate}, PA ${rec.pa_level}, ${rec.repeat_count} repeat(s) — review and apply`);
    onClose();
  }

  onMount(refresh);
  onDestroy(() => clearTimeout(timer));
</script>

<div class="fixed inset-0 z-50 grid place-items-center bg-black/60 p-4 backdrop-blur-sm" role="presentation"
     onclick={(e) => e.target === e.currentTarget && !running && onClose()}>
  <div class="card max-h-[92vh] w-full max-w-4xl overflow-y-auto p-6">
    <div class="flex items-start justify-between gap-4">
      <div>
        <h2 class="flex items-center gap-2 text-lg font-semibold"><Icon name="target" class="size-5 text-violet-300" />Radio survey</h2>
        <p class="mt-1 text-sm text-slate-400">
          Every answering node is measured on a few channels, at each data rate and PA level. The nRF24 has no
          signal strength reading: the margin is found by lowering the power (6 dB per level) until the weakest
          node starts losing packets.
        </p>
      </div>
      <button class="btn-ghost !p-2" onclick={onClose} disabled={running} aria-label="Close"><Icon name="x" /></button>
    </div>

    {#if !running}
      <div class="mt-5 flex flex-wrap items-end gap-5">
        <div>
          <span class="label">Data rates</span>
          <div class="seg">{#each RATES as r}<button class:on={rates[r]} onclick={() => (rates[r] = !rates[r])}>{r}</button>{/each}</div>
        </div>
        <div>
          <label class="label" for="svpk">Packets per point</label>
          <input id="svpk" type="number" min="20" max="1000" step="50" class="input w-28" bind:value={packets} />
        </div>
        <div>
          <span class="label">Margin wanted</span>
          <div class="seg">{#each [6, 12, 18] as m}<button class:on={margin === m} onclick={() => (margin = m)}>{m} dB</button>{/each}</div>
        </div>
        <button class="btn-primary ml-auto" onclick={start} disabled={!live.online || live.gateway?.dry_run || live.locked || live.gateway?.radio?.trial}>
          <Icon name="play" />{finished ? 'Run again' : 'Start survey'}
        </button>
      </div>
      <p class="mt-3 text-[11px] text-amber-200/80">
        The LED output stops while it runs (about 20 s to 1 min): run it at the soundcheck, not during the show.
        Nodes need firmware ≥ 2.8. Measure in the venue, ideally with the audience's phones around: a full hall
        absorbs more than an empty one, hence the margin.
      </p>
    {:else}
      <div class="mt-5">
        <div class="flex items-center justify-between text-xs text-slate-400">
          <span>{doc?.message}</span>
          <span>{doc?.progress?.done ?? 0}/{doc?.progress?.total ?? '…'} points</span>
        </div>
        <div class="mt-2 h-2 overflow-hidden rounded-full bg-white/[0.06]">
          <div class="h-full rounded-full bg-violet-400 transition-all" style="width: {pct}%"></div>
        </div>
        <div class="mt-3 flex justify-end">
          <button class="btn-ghost" onclick={cancel}><Icon name="stop" />Cancel</button>
        </div>
      </div>
    {/if}

    {#if doc?.state === 'failed' || doc?.state === 'error'}
      <div class="mt-4 rounded-xl bg-rose-500/10 px-4 py-3 text-sm text-rose-100">{doc.message}</div>
    {/if}

    {#if finished && rec}
      <div class="mt-5 flex flex-wrap items-center gap-3 rounded-xl {rec.meets_margin ? 'bg-emerald-400/10 text-emerald-100' : 'bg-amber-400/10 text-amber-100'} px-4 py-3 text-sm">
        <Icon name={rec.meets_margin ? 'check' : 'alert'} class="size-4" />
        <div>
          <div>Recommended: <b>channel {rec.channel}</b>, <b>{rec.data_rate}</b>, PA <b>{rec.pa_level}</b>,
            {rec.repeat_count} repeat(s) — full update of the rig in ~{rec.full_update_ms} ms,
            margin {rec.margin_at_least ? '≥ ' : ''}{rec.margin_db} dB, weakest node {rec.worst_pct} %</div>
          <div class="mt-0.5 text-xs opacity-80">{rec.reason}</div>
        </div>
        {#if onPick}
          <button class="btn-ghost ml-auto !py-1 text-xs" onclick={use}>Use in the draft</button>
        {/if}
      </div>
    {:else if finished}
      <div class="mt-5 rounded-xl bg-rose-500/10 px-4 py-3 text-sm text-rose-100">
        No setting reached every node at {target()} %: move the gateway antenna closer / higher, or check the nodes that fail below.
      </div>
    {/if}

    {#if rows.length}
      <div class="mt-5 overflow-x-auto">
        <table class="w-full min-w-[640px] text-xs">
          <thead class="text-left text-slate-500">
            <tr>
              <th class="py-1.5 pr-3 font-medium">Channel</th>
              <th class="pr-3 font-medium">Rate</th>
              {#each LEVELS as l}<th class="px-1 text-center font-medium">PA {l}</th>{/each}
              <th class="pl-3 font-medium">Best PA</th>
              <th class="font-medium">Margin</th>
              <th class="font-medium">Full update</th>
            </tr>
          </thead>
          <tbody>
            {#each rows as r}
              <tr data-rec={isRec(r) ? 1 : 0} class="border-t border-white/[0.05] {isRec(r) ? 'bg-violet-400/[0.07]' : ''}">
                <td class="py-1.5 pr-3 font-mono">{r.channel}{#if r.channel === doc.base?.channel}<span class="ml-1 text-[10px] text-violet-300">current</span>{/if}</td>
                <td class="pr-3">{r.rate}</td>
                {#each LEVELS as l}
                  {@const p = r.cells[l]}
                  <td class="px-1 py-1">
                    <div role="presentation" class="rounded-md px-2 py-1 text-center font-mono {cellClass(p)} {r.sum?.usable && r.sum.pa_level === l ? 'ring-1 ring-violet-300' : ''}"
                         onmouseenter={() => (hover = p ? { r, l, p } : null)} onmouseleave={() => (hover = null)}>
                      {p ? p.worst_pct + ' %' : '–'}
                    </div>
                  </td>
                {/each}
                <td class="pl-3">{r.sum?.usable ? r.sum.pa_level : '—'}{#if r.sum?.overload}<span class="ml-1 text-[10px] text-amber-300" title="Higher PA levels overload a node close to the antenna">overload</span>{/if}</td>
                <td>{r.sum?.usable ? (r.sum.margin_at_least ? '≥ ' : '') + r.sum.margin_db + ' dB' : '—'}</td>
                <td>{r.sum?.usable ? r.sum.full_update_ms + ' ms' : '—'}</td>
              </tr>
            {/each}
          </tbody>
        </table>
      </div>
      <div class="mt-2 min-h-5 text-[11px] text-slate-400">
        {#if hover}
          Channel {hover.r.channel}, {hover.r.rate}, PA {hover.l}: {hover.p.replied}/{doc.nodes.length} node(s) answered,
          mean {hover.p.mean_pct} %, above −64 dBm {hover.p.strong_pct} % · weakest:
          {#each weakest(hover.p) as w, i}{i ? ', ' : ' '}#{w.a} {w.v == null ? 'no reply' : w.v.toFixed(1) + ' %'}{/each}
        {:else}
          Cell = packets received by the weakest node (green ≥ {target()} %). Hover a cell for the weakest nodes.
        {/if}
      </div>
    {/if}

    {#if doc?.absent?.length || doc?.old_firmware?.length}
      <p class="mt-3 text-[11px] text-slate-500">
        {#if doc.absent.length}Not measured (not answering the presence polls): {doc.absent.map((a) => '#' + a).join(', ')}. {/if}
        {#if doc.old_firmware.length}Firmware older than 2.8 (cannot take part): {doc.old_firmware.map((a) => '#' + a).join(', ')}.{/if}
      </p>
    {/if}
  </div>
</div>
