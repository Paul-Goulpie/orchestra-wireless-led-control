<script>
  // Configuration history: list of the versions the gateway ran, diff of
  // the selected one against the active configuration, load / download.
  import { onMount } from 'svelte';
  import { api } from './api.js';
  import { toast } from './toast.svelte.js';
  import { lineDiff, pretty } from './diff.js';
  import Icon from './Icon.svelte';

  // active: active configuration text; onLoad(text): put it in the draft
  let { active, onClose, onLoad } = $props();

  let entries = $state([]);
  let loading = $state(true);
  let sel = $state(null);        // selected summary
  let selText = $state('');      // its configuration
  let diff = $derived(selText ? lineDiff(pretty(active), pretty(selText)) : null);

  onMount(async () => {
    try {
      entries = await api.history();
      const first = entries.find((e) => !e.current) ?? entries[0];
      if (first) select(first);
    } catch (e) {
      toast('Cannot load the history: ' + e.message, 'error');
    } finally {
      loading = false;
    }
  });

  async function select(e) {
    sel = e;
    selText = '';
    try { selText = (await api.historyEntry(e.id)).config; }
    catch (err) { toast(err.message, 'error'); }
  }

  const fmtTime = (t) => new Date(t).toLocaleString([], { dateStyle: 'short', timeStyle: 'medium' });
  function ago(t) {
    const s = (Date.now() - new Date(t)) / 1000;
    if (s < 60) return 'just now';
    if (s < 3600) return `${Math.floor(s / 60)} min ago`;
    if (s < 86400) return `${Math.floor(s / 3600)} h ago`;
    return `${Math.floor(s / 86400)} d ago`;
  }
</script>

<div class="fixed inset-0 z-50 grid place-items-center bg-black/60 p-4 backdrop-blur-sm" role="presentation"
     onclick={(e) => e.target === e.currentTarget && onClose()}>
  <div class="card flex h-[85vh] w-full max-w-6xl flex-col overflow-hidden">
    <div class="flex items-center justify-between gap-4 border-b border-white/[0.06] px-6 py-4">
      <div>
        <h2 class="flex items-center gap-2 text-lg font-semibold"><Icon name="history" class="size-5 text-violet-300" />Configuration history</h2>
        <p class="text-sm text-slate-400">Every configuration the gateway ran (last 50). Compare with the active one, load it into the editor to apply it again.</p>
      </div>
      <button class="btn-ghost !p-2" onclick={onClose} aria-label="Close"><Icon name="x" /></button>
    </div>

    <div class="flex min-h-0 flex-1 flex-col md:flex-row">
      <ul class="max-h-56 shrink-0 overflow-y-auto border-b border-white/[0.06] p-2 md:max-h-none md:w-80 md:border-b-0 md:border-r">
        {#if loading}
          <li class="p-4 text-sm text-slate-500">Loading…</li>
        {:else if !entries.length}
          <li class="p-4 text-sm text-slate-500">No history yet.</li>
        {/if}
        {#each entries as e (e.id)}
          <li>
            <button class="w-full rounded-xl px-3 py-2.5 text-left transition {sel?.id === e.id ? 'bg-white/[0.07] shadow-[inset_0_0_0_1px_rgb(255_255_255/0.06)]' : 'hover:bg-white/[0.04]'}"
                    onclick={() => select(e)}>
              <div class="flex items-center gap-2 text-sm">
                <span class="font-medium text-slate-200">{fmtTime(e.time)}</span>
                {#if e.current}<span class="chip bg-emerald-500/15 !py-0 text-[10px] text-emerald-200">active</span>{/if}
              </div>
              <div class="mt-0.5 truncate text-xs text-slate-500">{ago(e.time)} · {e.source}</div>
              <div class="mt-1 text-[11px] text-slate-400">{e.nodes} nodes · {e.universes} univ. · ch {e.channel} · {e.data_rate}</div>
            </button>
          </li>
        {/each}
      </ul>

      <div class="flex min-h-0 min-w-0 flex-1 flex-col">
        {#if sel}
          <div class="flex flex-wrap items-center gap-3 border-b border-white/[0.06] px-5 py-3 text-sm">
            {#if diff}
              {#if sel.current || (!diff.added && !diff.removed)}
                <span class="text-slate-400">Identical to the active configuration.</span>
              {:else}
                <span class="text-slate-400">Active → this version:</span>
                <span class="chip bg-emerald-500/15 text-emerald-200">+{diff.added}</span>
                <span class="chip bg-rose-500/15 text-rose-200">−{diff.removed}</span>
              {/if}
            {/if}
            <div class="ml-auto flex gap-2">
              <a class="btn-ghost" href="/api/history/{sel.id}/download"><Icon name="download" />Download</a>
              <button class="btn-primary" disabled={!selText || sel.current} onclick={() => { onLoad(selText); onClose(); }}>
                <Icon name="undo" />Load into the editor
              </button>
            </div>
          </div>
          <div class="min-h-0 flex-1 overflow-auto p-3 font-mono text-[12px] leading-relaxed">
            {#if !diff}
              <div class="p-4 text-slate-500">Loading…</div>
            {:else}
              {#each diff.lines as l}
                {#if l.t === '…'}
                  <div class="my-1 rounded bg-white/[0.03] px-3 py-0.5 text-[11px] text-slate-500">⋯ {l.s}</div>
                {:else}
                  <div class="flex whitespace-pre {l.t === '+' ? 'bg-emerald-500/10 text-emerald-200' : l.t === '-' ? 'bg-rose-500/10 text-rose-200' : 'text-slate-400'}">
                    <span class="w-10 shrink-0 select-none pr-2 text-right text-slate-600">{l.a ?? ''}</span>
                    <span class="w-10 shrink-0 select-none pr-2 text-right text-slate-600">{l.b ?? ''}</span>
                    <span class="w-4 shrink-0 select-none">{l.t}</span>{l.s}
                  </div>
                {/if}
              {/each}
            {/if}
          </div>
        {:else if !loading}
          <div class="grid flex-1 place-items-center text-sm text-slate-500">Select a version.</div>
        {/if}
      </div>
    </div>
  </div>
</div>
