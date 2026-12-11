<script>
  import { onMount, tick } from 'svelte';
  import { api } from '../lib/api.js';
  import { clock } from '../lib/format.js';
  import Icon from '../lib/Icon.svelte';

  const MAX = 5000;
  const LEVELS = ['DBG', 'INF', 'WRN', 'ERR'];
  const levelStyle = {
    DBG: 'text-slate-500', INF: 'text-sky-300', WRN: 'text-amber-300', ERR: 'text-rose-400',
  };

  let entries = $state([]);
  let shown = $state({ DBG: true, INF: true, WRN: true, ERR: true });
  let search = $state('');
  let paused = $state(false);
  let streaming = $state(false);
  let follow = $state(true);
  let box;
  let queue = $state([]);   // entries received while paused

  let filtered = $derived.by(() => {
    const q = search.trim().toLowerCase();
    return entries.filter((e) => shown[e.level] && (!q || e.msg.toLowerCase().includes(q)));
  });
  let counts = $derived.by(() => {
    const c = { DBG: 0, INF: 0, WRN: 0, ERR: 0 };
    for (const e of entries) c[e.level]++;
    return c;
  });

  function add(list) {
    entries.push(...list);
    if (entries.length > MAX) entries.splice(0, entries.length - MAX);
  }

  async function scrollEnd() {
    if (!follow) return;
    await tick();
    if (box) box.scrollTop = box.scrollHeight;
  }

  function onScroll() {
    follow = box.scrollHeight - box.scrollTop - box.clientHeight < 40;
  }

  function togglePause() {
    paused = !paused;
    if (!paused && queue.length) { add(queue); queue = []; scrollEnd(); }
  }

  function download() {
    const txt = filtered.map((e) => `${new Date(e.t).toISOString()} [${e.level}] ${e.msg}`).join('\n') + '\n';
    const a = Object.assign(document.createElement('a'), {
      href: URL.createObjectURL(new Blob([txt], { type: 'text/plain' })), download: 'orchgateway.log' });
    a.click();
    URL.revokeObjectURL(a.href);
  }

  $effect(() => { filtered.length; scrollEnd(); });

  onMount(() => {
    let es;
    let closed = false;
    (async () => {
      try { add(await api.logs(1000)); } catch { /* shown as empty */ }
      if (closed) return;
      es = new EventSource('/api/logs/stream');
      es.onopen = () => (streaming = true);
      es.onerror = () => (streaming = false);
      es.addEventListener('log', (ev) => {
        const e = JSON.parse(ev.data);
        if (paused) queue.push(e);
        else add([e]);
      });
    })();
    return () => { closed = true; es?.close(); };
  });
</script>

<div class="mb-6 flex flex-wrap items-end justify-between gap-3">
  <div>
    <h1 class="text-2xl font-semibold tracking-tight">Logs</h1>
    <p class="mt-1 flex items-center gap-2 text-sm text-slate-400">
      <span class="size-2 rounded-full {streaming && !paused ? 'bg-emerald-400 dot-live' : 'bg-slate-600'}"></span>
      orchgateway.service journal · {streaming ? (paused ? `paused (${queue.length} waiting)` : 'live') : 'offline'}
    </p>
  </div>
</div>

<div class="card mb-3 flex flex-wrap items-center gap-3 px-4 py-3">
  <div class="flex gap-1.5">
    {#each LEVELS as l}
      <button class="chip border transition {shown[l] ? 'border-white/15 bg-white/[0.07] ' + levelStyle[l] : 'border-white/[0.05] text-slate-600'}"
              onclick={() => (shown[l] = !shown[l])}>{l} <span class="tabular-nums opacity-60">{counts[l]}</span></button>
    {/each}
  </div>
  <div class="relative min-w-48 flex-1">
    <Icon name="search" class="absolute left-2.5 top-2.5 size-4 text-slate-500" />
    <input class="input !pl-8" placeholder="Search…" bind:value={search} />
  </div>
  <button class="btn-ghost" onclick={togglePause}><Icon name={paused ? 'play' : 'pause'} />{paused ? 'Resume' : 'Pause'}</button>
  <button class="btn-ghost" onclick={download}><Icon name="download" />Download</button>
</div>

<div class="card overflow-hidden">
  <div bind:this={box} onscroll={onScroll} class="h-[calc(100dvh-17rem)] min-h-80 overflow-y-auto p-3 font-mono text-[12px] leading-[1.55]">
    {#each filtered as e, i (i)}
      <div class="flex gap-3 rounded px-1.5 hover:bg-white/[0.03] {e.level === 'ERR' ? 'bg-rose-500/[0.06]' : e.level === 'WRN' ? 'bg-amber-400/[0.04]' : ''}">
        <span class="shrink-0 text-slate-600">{clock(e.t)}</span>
        <span class="w-7 shrink-0 font-semibold {levelStyle[e.level]}">{e.level}</span>
        <span class="min-w-0 whitespace-pre-wrap break-words text-slate-300">{e.msg}</span>
      </div>
    {:else}
      <div class="p-6 text-center font-sans text-sm text-slate-500">No log entries.</div>
    {/each}
  </div>
</div>
{#if !follow}
  <button class="btn-primary fixed bottom-24 left-1/2 z-30 -translate-x-1/2 md:bottom-8" onclick={() => { follow = true; scrollEnd(); }}>
    <Icon name="chevron" />Jump to latest
  </button>
{/if}
