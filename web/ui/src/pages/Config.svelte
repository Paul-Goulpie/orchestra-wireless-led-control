<script>
  import { onMount } from 'svelte';
  import { api } from '../lib/api.js';
  import { live } from '../lib/live.svelte.js';
  import { toast } from '../lib/toast.svelte.js';
  import { channelMHz } from '../lib/format.js';
  import Icon from '../lib/Icon.svelte';
  import ScanModal from '../lib/ScanModal.svelte';
  import SurveyModal from '../lib/SurveyModal.svelte';
  import HistoryModal from '../lib/HistoryModal.svelte';

  let scanOpen = $state(false);
  let surveyOpen = $state(false);
  let historyOpen = $state(false);

  function loadVersion(t) {
    setDraft(t);
    toast('Version loaded into the editor: review it, then Apply.', 'ok');
  }

  const RATES = ['250kbps', '1mbps', '2mbps'];
  const PAS = ['min', 'low', 'high', 'max'];

  let original = $state('');      // active configuration text (gateway)
  let text = $state('');          // draft, as JSON text
  let model = $state(null);       // draft, parsed (null if the text is not valid JSON)
  let parseError = $state('');
  let mode = $state('form');
  let loading = $state(true);
  let problems = $state([]);
  let validating = $state(false);
  let applying = $state(false);
  let confirmOpen = $state(false);
  let genOpen = $state(false);
  let advanced = $state(false);
  let homeOpen = $state(false);
  // Nodes that answered with a firmware that cannot follow a channel change
  let oldFirmware = $derived(live.nodes.filter((n) => n.uplink?.firmware &&
    n.uplink.firmware.localeCompare('2.7', undefined, { numeric: true }) < 0).length);
  let trialOn = $derived(!!live.gateway?.radio?.trial);
  let remoteChanged = $state(false);
  let nodeFilter = $state('');
  let fileInput;

  const normalize = (t) => { try { return JSON.stringify(JSON.parse(t)); } catch { return t; } };
  let dirty = $derived(normalize(text) !== normalize(original));

  function setDraft(t) {
    text = t;
    try {
      const m = JSON.parse(t);
      if (m && typeof m === 'object' && !Array.isArray(m)) {
        m.radio ??= {}; m.network ??= {}; m.universes ??= []; m.nodes ??= [];
      }
      model = m;
      parseError = '';
    } catch (e) {
      model = null;
      parseError = e.message;
      if (mode === 'form') mode = 'json';
    }
  }

  async function load() {
    loading = true;
    try {
      const r = await api.config();
      original = r.text;
      setDraft(r.text);
      remoteChanged = false;
    } catch (e) {
      toast('Cannot load the configuration: ' + e.message, 'error');
    } finally {
      loading = false;
    }
  }

  // Form edits rewrite the JSON text
  $effect(() => {
    if (mode === 'form' && model) text = JSON.stringify(model, null, 2);
  });

  // Live validation by the gateway (single source of truth)
  let vTimer;
  $effect(() => {
    const t = text;
    clearTimeout(vTimer);
    if (!t) return;
    vTimer = setTimeout(async () => {
      validating = true;
      try { problems = (await api.validate(t)).problems; }
      catch (e) { problems = ['Validation unavailable: ' + e.message]; }
      finally { validating = false; }
    }, 350);
  });

  // Configuration applied elsewhere (another browser, SIGHUP, busctl)
  let seenEvents = live.configEvents;
  $effect(() => {
    if (live.configEvents === seenEvents) return;
    seenEvents = live.configEvents;
    if (applying) return;
    if (dirty) remoteChanged = true;
    else { load(); toast('The configuration was changed on the gateway.'); }
  });

  onMount(load);

  // ---- form helpers -----------------------------------------------------------

  function addUniverse() {
    const id = Math.max(0, ...model.universes.map((u) => u.id || 0)) + 1;
    model.universes.push({ name: `universe_${id}`, id, multicast: `239.255.${id >> 8}.${id & 255}`, port: 5568 });
  }

  function addNode() {
    const used = new Set(model.nodes.map((n) => n.address));
    let address = 1;
    while (used.has(address) && address < 63) address++;
    const last = model.nodes[model.nodes.length - 1];
    const leds = last?.num_leds ?? 10;
    let universe_id = last?.universe_id ?? model.universes[0]?.id ?? 1;
    let dmx_start = last ? last.dmx_start + (last.num_leds ?? 10) * 3 : 1;
    if (dmx_start + leds * 3 - 1 > 512) {
      universe_id = universe_id + 1;
      dmx_start = 1;
    }
    model.nodes.push({ name: `node_${String(address).padStart(2, '0')}`, address, num_leds: leds, universe_id, dmx_start });
  }

  let visibleNodes = $derived.by(() => {
    if (!model?.nodes) return [];
    const f = nodeFilter.trim().toLowerCase();
    return model.nodes
      .map((n, i) => ({ n, i }))
      .filter(({ n }) => !f || String(n.name ?? '').toLowerCase().includes(f) ||
              String(n.address) === f || `u${n.universe_id}` === f);
  });

  // ---- generator --------------------------------------------------------------

  let gen = $state({ count: 60, first: 1, universe: 1, perUniverse: 17, leds: 10, prefix: 'musician_' });

  function generate() {
    const nodes = [];
    for (let i = 0; i < gen.count; i++) {
      const address = gen.first + i;
      nodes.push({
        name: `${gen.prefix}${String(i + 1).padStart(2, '0')}`,
        address,
        num_leds: gen.leds,
        universe_id: gen.universe + Math.floor(i / gen.perUniverse),
        dmx_start: 1 + (i % gen.perUniverse) * gen.leds * 3,
      });
    }
    const ids = new Set(model.universes.map((u) => u.id));
    for (const n of nodes) {
      if (!ids.has(n.universe_id)) {
        const id = n.universe_id;
        model.universes.push({ name: `universe_${id}`, id, multicast: `239.255.${id >> 8}.${id & 255}`, port: 5568 });
        ids.add(id);
      }
    }
    model.nodes = nodes;
    genOpen = false;
    toast(`${nodes.length} nodes generated — review, then apply.`);
  }
  let genFits = $derived(gen.perUniverse * gen.leds * 3 <= 512 && gen.first + gen.count - 1 <= 63);

  // ---- presence polling -------------------------------------------------------
  // Addresses the gateway reports absent (polled, no reply), still polled in the draft
  let absentNodes = $derived(model?.nodes ? live.nodes
    .filter((ln) => ln.uplink?.presence === 'absent' &&
                    model.nodes.some((n) => n.address === ln.address && n.poll !== false))
    .map((ln) => ln.address) : []);
  function skipAbsent() {
    const set = new Set(absentNodes);
    for (const n of model.nodes) if (set.has(n.address)) n.poll = false;
    toast(`${set.size} node(s) no longer polled — apply to confirm`);
  }

  // ---- import / export --------------------------------------------------------

  async function importFile(e) {
    const f = e.target.files?.[0];
    e.target.value = '';
    if (!f) return;
    if (f.size > 512 * 1024) { toast('File too large.', 'error'); return; }
    setDraft(await f.text());
    toast(`${f.name} loaded into the editor — not applied yet.`);
  }

  function downloadDraft() {
    const blob = new Blob([text.endsWith('\n') ? text : text + '\n'], { type: 'application/json' });
    const a = Object.assign(document.createElement('a'), {
      href: URL.createObjectURL(blob), download: 'orchgateway-draft.json' });
    a.click();
    URL.revokeObjectURL(a.href);
  }

  // ---- apply ------------------------------------------------------------------

  let changes = $derived.by(() => {
    if (!model) return null;
    let o;
    try { o = JSON.parse(original); } catch { return null; }
    const radio = Object.keys({ ...o.radio, ...model.radio })
      .filter((k) => JSON.stringify(o.radio?.[k]) !== JSON.stringify(model.radio?.[k]));
    const net = Object.keys({ ...o.network, ...model.network })
      .filter((k) => JSON.stringify(o.network?.[k]) !== JSON.stringify(model.network?.[k]));
    const oNodes = new Map((o.nodes ?? []).map((n) => [n.address, n]));
    const nNodes = new Map((model.nodes ?? []).map((n) => [n.address, n]));
    let added = 0, removed = 0, remapped = 0, renamed = 0, polling = 0;
    for (const [a, n] of nNodes) {
      const p = oNodes.get(a);
      if (!p) added++;
      else if (p.universe_id !== n.universe_id || p.dmx_start !== n.dmx_start || p.num_leds !== n.num_leds) remapped++;
      else if (p.name !== n.name) renamed++;
      if (p && (p.poll !== false) !== (n.poll !== false)) polling++;
    }
    for (const a of oNodes.keys()) if (!nNodes.has(a)) removed++;
    const oU = new Set((o.universes ?? []).map((u) => u.id));
    const nU = new Set((model.universes ?? []).map((u) => u.id));
    return {
      radio, net, added, removed, remapped, renamed, polling,
      uAdded: [...nU].filter((x) => !oU.has(x)), uRemoved: [...oU].filter((x) => !nU.has(x)),
      hw: radio.some((k) => ['spi_device', 'spi_speed_hz', 'ce_pin', 'irq_pin'].includes(k)),
    };
  });

  async function apply() {
    applying = true;
    try {
      const r = await api.apply(text);
      if (r.applied) {
        if (r.messages.some((m) => m.includes('on trial')))
          toast('Radio change on trial: keep it from the banner within 30 s.', 'ok', 6000);
        else
          toast('Configuration applied and saved.', 'ok');
        confirmOpen = false;
        await load();
      } else {
        problems = r.messages;
        toast('Not applied:\n' + r.messages.slice(-1)[0], 'error', 7000);
        confirmOpen = false;
      }
    } catch (e) {
      toast('Apply failed: ' + e.message, 'error');
    } finally {
      applying = false;
    }
  }

  async function reloadFile() {
    try {
      const r = await api.reload();
      toast(r.applied ? 'Configuration file re-read and applied.' : 'File not applied:\n' + r.messages.join('\n'),
            r.applied ? 'ok' : 'error', 7000);
      if (r.applied) await load();
    } catch (e) { toast(e.message, 'error'); }
  }
</script>

<div class="mb-6 flex flex-wrap items-end justify-between gap-3">
  <div>
    <h1 class="text-2xl font-semibold tracking-tight">Configuration</h1>
    <p class="mt-1 text-sm text-slate-400">Edit the draft, then apply it: the gateway switches live, between two radio bursts.</p>
  </div>
  <div class="flex flex-wrap gap-2">
    <input type="file" accept=".json,application/json" class="hidden" bind:this={fileInput} onchange={importFile} />
    <button class="btn-ghost" onclick={() => (historyOpen = true)}><Icon name="history" />History</button>
    <button class="btn-ghost" onclick={() => fileInput.click()}><Icon name="upload" />Import</button>
    <a class="btn-ghost" href="/api/config/export"><Icon name="download" />Export active</a>
    <button class="btn-ghost" onclick={downloadDraft} disabled={!dirty}><Icon name="download" />Download draft</button>
  </div>
</div>

{#if live.locked}
  <div class="card mb-4 flex items-center gap-2 border-rose-400/30 px-4 py-3 text-sm text-rose-100">
    <Icon name="lock" class="size-4" />Show mode: the configuration is read-only. Unlock it from the sidebar to apply changes.
  </div>
{/if}

{#if remoteChanged}
  <div class="card mb-4 flex flex-wrap items-center justify-between gap-3 border-amber-400/30 px-4 py-3 text-sm">
    <span class="flex items-center gap-2 text-amber-100"><Icon name="alert" />The configuration was changed on the gateway while you were editing.</span>
    <button class="btn-ghost" onclick={load}><Icon name="refresh" />Load it (discard my draft)</button>
  </div>
{/if}

<!-- Toolbar -->
<div class="card sticky top-2 z-30 mb-4 flex flex-wrap items-center gap-3 px-4 py-3">
  <div class="seg">
    <button class:on={mode === 'form'} onclick={() => model && (mode = 'form')} disabled={!model}><span class="flex items-center gap-1.5"><Icon name="form" class="size-3.5" />Form</span></button>
    <button class:on={mode === 'json'} onclick={() => (mode = 'json')}><span class="flex items-center gap-1.5"><Icon name="code" class="size-3.5" />JSON</span></button>
  </div>

  <div class="flex min-w-0 items-center gap-2 text-sm">
    {#if parseError}
      <span class="chip bg-rose-500/15 text-rose-200"><Icon name="alert" class="size-3.5" />JSON error</span>
    {:else if validating}
      <span class="chip bg-white/[0.05] text-slate-400">Checking…</span>
    {:else if problems.length}
      <span class="chip bg-rose-500/15 text-rose-200"><Icon name="alert" class="size-3.5" />{problems.length} problem{problems.length > 1 ? 's' : ''}</span>
    {:else}
      <span class="chip bg-emerald-500/15 text-emerald-200"><Icon name="check" class="size-3.5" />Valid</span>
    {/if}
    {#if dirty}<span class="chip bg-violet-500/15 text-violet-200">unsaved changes</span>{/if}
  </div>

  <div class="ml-auto flex gap-2">
    <button class="btn-ghost" onclick={reloadFile} disabled={live.locked} title="Re-read /etc/orchgateway.json"><Icon name="refresh" /><span class="hidden sm:inline">Re-read file</span></button>
    <button class="btn-ghost" onclick={() => setDraft(original)} disabled={!dirty}><Icon name="undo" />Discard</button>
    <button class="btn-primary" onclick={() => (confirmOpen = true)} disabled={live.locked || trialOn || !dirty || !!parseError || problems.length > 0 || validating}
            title={trialOn ? 'Keep or revert the radio change first' : undefined}>
      <Icon name="zap" />Apply
    </button>
  </div>
</div>

{#if parseError || problems.length}
  <div class="card mb-4 border-rose-400/20 px-4 py-3">
    <ul class="space-y-1 text-sm text-rose-200">
      {#if parseError}<li class="flex gap-2"><Icon name="alert" class="mt-0.5 size-4 shrink-0" />{parseError}</li>{/if}
      {#each problems as p}<li class="flex gap-2"><Icon name="alert" class="mt-0.5 size-4 shrink-0" />{p}</li>{/each}
    </ul>
  </div>
{/if}

{#if loading}
  <div class="card p-10 text-center text-sm text-slate-500">Loading…</div>
{:else if mode === 'json' || !model}
  <div class="card overflow-hidden">
    <textarea class="block h-[65vh] w-full resize-y bg-transparent p-4 font-mono text-[12.5px] leading-relaxed text-slate-200 outline-none"
              spellcheck="false" value={text} oninput={(e) => setDraft(e.target.value)}></textarea>
  </div>
{:else}
  <div class="grid gap-4 xl:grid-cols-2">
    <!-- Radio -->
    <section class="card p-5">
      <div class="card-title mb-4 flex items-center gap-1.5"><Icon name="radio" class="size-3.5" />Radio</div>
      <div class="space-y-5">
        <div>
          <div class="flex items-baseline justify-between">
            <label class="label" for="ch">RF channel</label>
            <span class="flex items-center gap-3 text-xs text-slate-400">{channelMHz(model.radio.channel ?? 76)} MHz
              <button class="btn-ghost !px-2 !py-0.5 text-[11px]" onclick={() => (scanOpen = true)} disabled={live.locked}><Icon name="radio" class="size-3" />Scan</button>
              <button class="btn-ghost !px-2 !py-0.5 text-[11px]" onclick={() => (surveyOpen = true)} disabled={live.locked}><Icon name="target" class="size-3" />Survey</button></span>
          </div>
          <div class="flex items-center gap-3">
            <input id="ch" type="range" min="0" max="83" class="w-full accent-violet-400" bind:value={model.radio.channel} />
            <input type="number" min="0" max="83" class="input w-20" bind:value={model.radio.channel} />
          </div>
          <p class="mt-1 text-[11px] text-slate-500">Nodes with firmware ≥ 2.7 follow a change (beacon on); older ones only listen on the channel they were flashed with. Limited to 0–83, the 2.4 GHz ISM band (0–82 at 2 Mbps, which is 2 MHz wide).</p>
        </div>
        <div class="flex flex-wrap gap-6">
          <div>
            <span class="label">Data rate</span>
            <div class="seg">{#each RATES as v}<button class:on={(model.radio.data_rate ?? '1mbps') === v} onclick={() => (model.radio.data_rate = v)}>{v}</button>{/each}</div>
          </div>
          <div>
            <span class="label">PA level</span>
            <div class="seg">{#each PAS as v}<button class:on={(model.radio.pa_level ?? 'max') === v} onclick={() => (model.radio.pa_level = v)}>{v}</button>{/each}</div>
          </div>
        </div>
        <div class="grid grid-cols-2 gap-4">
          <div><label class="label" for="rep">Repeats per packet</label><input id="rep" type="number" min="0" max="5" class="input" bind:value={model.radio.repeat_count} placeholder="1" /></div>
          <div><label class="label" for="sync">SYNC copies per burst</label><input id="sync" type="number" min="0" max="10" class="input" bind:value={model.radio.sync_count} placeholder="3" /></div>
          <div><label class="label" for="poll">Presence poll interval (ms, 0 = off)</label><input id="poll" type="number" min="0" max="60000" step="50" class="input" bind:value={model.radio.poll_interval_ms} placeholder="0" /></div>
          <div><label class="label" for="pidle">Poll only after (ms without DMX change)</label><input id="pidle" type="number" min="0" max="60000" step="50" class="input" bind:value={model.radio.poll_idle_ms} placeholder="300" /></div>
        </div>
        <p class="-mt-2 text-[11px] text-slate-500">Polling asks one node at a time to answer (firmware ≥ 2.6), only while the DMX is still, so it never delays a cue.
          About 5 ms of radio per poll: at 250 ms a 60-node rig is checked every 15 s.</p>
        <button class="flex items-center gap-1 text-xs text-slate-400 hover:text-slate-200" onclick={() => (advanced = !advanced)}>
          <Icon name="chevron" class="size-3.5 transition {advanced ? 'rotate-180' : ''}" />Hardware (SPI, GPIO)
        </button>
        {#if advanced}
          <div class="grid grid-cols-2 gap-4">
            <div><label class="label" for="spi">SPI device</label><input id="spi" class="input font-mono" bind:value={model.radio.spi_device} /></div>
            <div><label class="label" for="spis">SPI speed (Hz)</label><input id="spis" type="number" class="input" bind:value={model.radio.spi_speed_hz} /></div>
            <div><label class="label" for="ce">CE line</label><input id="ce" type="number" class="input" bind:value={model.radio.ce_pin} /></div>
            <div><label class="label" for="irq">IRQ line (-1 = none)</label><input id="irq" type="number" class="input" bind:value={model.radio.irq_pin} /></div>
          </div>
          <p class="text-[11px] text-amber-200/80">Changing these re-initializes the radio.</p>
        {/if}
        <button class="flex items-center gap-1 text-xs text-slate-400 hover:text-slate-200" onclick={() => (homeOpen = !homeOpen)}>
          <Icon name="chevron" class="size-3.5 transition {homeOpen ? 'rotate-180' : ''}" />Home channel &amp; beacon
        </button>
        {#if homeOpen}
          <div class="grid grid-cols-2 gap-4">
            <div><label class="label" for="hch">Home channel</label><input id="hch" type="number" min="0" max="83" class="input" bind:value={model.radio.home_channel} placeholder="76" /></div>
            <div>
              <span class="label">Home data rate</span>
              <div class="seg">{#each RATES as v}<button class:on={(model.radio.home_data_rate ?? '1mbps') === v} onclick={() => (model.radio.home_data_rate = v)}>{v}</button>{/each}</div>
            </div>
            <div><label class="label" for="bcn">Beacon interval (ms, 0 = off)</label><input id="bcn" type="number" min="0" max="10000" step="100" class="input" bind:value={model.radio.beacon_interval_ms} placeholder="1000" /></div>
          </div>
          <p class="text-[11px] text-slate-500">The home channel is the one the nodes were built with (firmware RADIO_CHANNEL / RADIO_RATE_KBPS): a node that loses the gateway looks for the beacon there, then joins the working channel it announces. With the beacon off, a channel change is neither announced nor followed.</p>
        {/if}
      </div>
    </section>

    <!-- Network -->
    <section class="card p-5">
      <div class="card-title mb-4 flex items-center gap-1.5"><Icon name="wifi" class="size-3.5" />Network &amp; timing</div>
      <div class="grid gap-4 sm:grid-cols-3">
        <div><label class="label" for="to">Source timeout (ms)</label><input id="to" type="number" class="input" bind:value={model.network.sacn_timeout_ms} placeholder="2000" /></div>
        <div><label class="label" for="rf">Refresh interval (ms)</label><input id="rf" type="number" class="input" bind:value={model.network.refresh_interval_ms} placeholder="1000" /></div>
        <div><label class="label" for="co">Coalesce window (ms)</label><input id="co" type="number" class="input" bind:value={model.network.coalesce_ms} placeholder="2" /></div>
      </div>
      <p class="mt-3 text-[11px] leading-relaxed text-slate-500">
        Source timeout: blackout of a universe's nodes when its controller goes silent.
        Refresh: unchanged nodes are re-sent at this interval. Coalesce: wait after the first changed
        universe so that a whole controller frame leaves in one burst.
      </p>

      <div class="mt-6 flex items-center justify-between">
        <div class="card-title">Universes</div>
        <button class="btn-ghost !px-2.5 !py-1.5 text-xs" onclick={addUniverse}><Icon name="plus" class="size-3.5" />Add</button>
      </div>
      <div class="mt-3 space-y-2">
        {#each model.universes as u, i (i)}
          <div class="grid grid-cols-[4.5rem_1fr_1fr_auto] items-center gap-2">
            <input type="number" class="input" bind:value={u.id} title="Universe id" />
            <input class="input" bind:value={u.name} placeholder="name" />
            <input class="input font-mono text-xs" bind:value={u.multicast} placeholder="239.255.0.1" />
            <button class="btn-ghost !p-2 text-slate-500 hover:text-rose-300" onclick={() => model.universes.splice(i, 1)} title="Remove"><Icon name="trash" /></button>
          </div>
        {/each}
      </div>
    </section>

    <!-- Nodes -->
    <section class="card p-5 xl:col-span-2">
      <div class="mb-4 flex flex-wrap items-center gap-3">
        <div class="card-title">Nodes ({model.nodes.length})</div>
        <div class="relative ml-auto">
          <Icon name="search" class="absolute left-2.5 top-2.5 size-4 text-slate-500" />
          <input class="input w-48 !pl-8" placeholder="Filter: name, address, u3" bind:value={nodeFilter} />
        </div>
        {#if absentNodes.length}
          <button class="btn-ghost text-xs" onclick={skipAbsent} title="Stop polling the {absentNodes.length} node(s) that did not answer: {absentNodes.join(', ')}">Don't poll absent ({absentNodes.length})</button>
        {/if}
        <button class="btn-ghost text-xs" onclick={() => (genOpen = true)}><Icon name="wand" class="size-3.5" />Generate…</button>
        <button class="btn-ghost text-xs" onclick={addNode}><Icon name="plus" class="size-3.5" />Add node</button>
      </div>
      <div class="overflow-x-auto">
        <table class="w-full min-w-[40rem] text-sm">
          <thead>
            <tr class="text-left text-[11px] uppercase tracking-wider text-slate-500">
              <th class="pb-2 pr-2 font-medium">Address</th><th class="pb-2 pr-2 font-medium">Name</th>
              <th class="pb-2 pr-2 font-medium">Universe</th><th class="pb-2 pr-2 font-medium">DMX start</th>
              <th class="pb-2 pr-2 font-medium">LEDs</th><th class="pb-2 pr-2 font-medium">Channels</th>
              <th class="pb-2 pr-2 font-medium" title="Presence polling (firmware ≥ 2.6). Untick the addresses with no node behind them.">Poll</th><th></th>
            </tr>
          </thead>
          <tbody>
            {#each visibleNodes as { n, i } (i)}
              <tr class="border-t border-white/[0.04]">
                <td class="py-1.5 pr-2"><input type="number" min="1" max="63" class="input w-20" bind:value={n.address} /></td>
                <td class="py-1.5 pr-2"><input class="input" bind:value={n.name} /></td>
                <td class="py-1.5 pr-2">
                  <select class="input w-32" bind:value={n.universe_id}>
                    {#each model.universes as u (u.id)}<option value={u.id}>{u.id} · {u.name}</option>{/each}
                    {#if !model.universes.some((u) => u.id === n.universe_id)}<option value={n.universe_id}>{n.universe_id} (missing)</option>{/if}
                  </select>
                </td>
                <td class="py-1.5 pr-2"><input type="number" min="1" max="512" class="input w-24" bind:value={n.dmx_start} /></td>
                <td class="py-1.5 pr-2"><input type="number" min="1" max="10" class="input w-20" bind:value={n.num_leds} /></td>
                <td class="py-1.5 pr-2 font-mono text-xs text-slate-400">{n.dmx_start}–{n.dmx_start + (n.num_leds ?? 10) * 3 - 1}</td>
                <td class="py-1.5 pr-2"><input type="checkbox" class="size-4 accent-violet-400" checked={n.poll !== false}
                    onchange={(e) => { if (e.currentTarget.checked) delete n.poll; else n.poll = false; }} title="Presence polling" /></td>
                <td class="py-1.5 text-right"><button class="btn-ghost !p-2 text-slate-500 hover:text-rose-300" onclick={() => model.nodes.splice(i, 1)} title="Remove"><Icon name="trash" /></button></td>
              </tr>
            {/each}
          </tbody>
        </table>
      </div>
    </section>
  </div>
{/if}

<!-- Apply confirmation -->
{#if confirmOpen && changes}
  <div class="fixed inset-0 z-50 grid place-items-center bg-black/60 p-4 backdrop-blur-sm" role="presentation" onclick={(e) => e.target === e.currentTarget && !applying && (confirmOpen = false)}>
    <div class="card w-full max-w-md p-6">
      <h2 class="text-lg font-semibold">Apply this configuration?</h2>
      <ul class="mt-4 space-y-2 text-sm text-slate-300">
        {#if changes.radio.length}<li class="flex gap-2"><Icon name="radio" class="mt-0.5 size-4 shrink-0 text-violet-300" />Radio: {changes.radio.join(', ')}</li>{/if}
        {#if changes.net.length}<li class="flex gap-2"><Icon name="wifi" class="mt-0.5 size-4 shrink-0 text-violet-300" />Network: {changes.net.join(', ')}</li>{/if}
        {#if changes.uAdded.length}<li>Universes added: {changes.uAdded.join(', ')}</li>{/if}
        {#if changes.uRemoved.length}<li>Universes removed: {changes.uRemoved.join(', ')}</li>{/if}
        {#if changes.added}<li>{changes.added} node(s) added</li>{/if}
        {#if changes.removed}<li>{changes.removed} node(s) removed — they are blacked out</li>{/if}
        {#if changes.remapped}<li>{changes.remapped} node(s) remapped — dark until the next controller frame</li>{/if}
        {#if changes.renamed}<li>{changes.renamed} node(s) renamed</li>{/if}
        {#if changes.polling}<li>presence polling changed on {changes.polling} node(s)</li>{/if}
      </ul>
      {#if (changes.radio.includes('channel') || changes.radio.includes('data_rate')) && (model.radio.beacon_interval_ms ?? 1000) > 0}
        <div class="mt-4 flex gap-2 rounded-lg bg-sky-400/10 px-3 py-2 text-sm text-sky-100">
          <Icon name="radio" class="mt-0.5 size-4 shrink-0" /><span>The nodes are told to follow and switch together. The change is <b>on trial</b>:
          keep it from the banner within 30 s, or the gateway goes back to the current channel by itself.</span>
        </div>
        {#if oldFirmware}
          <div class="mt-2 flex gap-2 rounded-lg bg-amber-400/10 px-3 py-2 text-sm text-amber-100">
            <Icon name="alert" class="mt-0.5 size-4 shrink-0" />{oldFirmware} node(s) report a firmware older than 2.7: they will not follow.
          </div>
        {/if}
      {:else if changes.radio.includes('channel') || changes.radio.includes('data_rate')}
        <div class="mt-4 flex gap-2 rounded-lg bg-amber-400/10 px-3 py-2 text-sm text-amber-100">
          <Icon name="alert" class="mt-0.5 size-4 shrink-0" />The beacon is off: the change is not announced, the nodes stop receiving until they are reflashed or the beacon is back.
        </div>
      {:else if changes.hw}
        <div class="mt-4 flex gap-2 rounded-lg bg-amber-400/10 px-3 py-2 text-sm text-amber-100">
          <Icon name="alert" class="mt-0.5 size-4 shrink-0" />The radio is re-initialized: a short interruption.
        </div>
      {/if}
      <div class="mt-6 flex justify-end gap-2">
        <button class="btn-ghost" onclick={() => (confirmOpen = false)} disabled={applying}>Cancel</button>
        <button class="btn-primary" onclick={apply} disabled={applying}><Icon name="zap" />{applying ? 'Applying…' : 'Apply now'}</button>
      </div>
    </div>
  </div>
{/if}

<!-- Generator -->
{#if genOpen}
  <div class="fixed inset-0 z-50 grid place-items-center bg-black/60 p-4 backdrop-blur-sm" role="presentation" onclick={(e) => e.target === e.currentTarget && (genOpen = false)}>
    <div class="card w-full max-w-md p-6">
      <h2 class="flex items-center gap-2 text-lg font-semibold"><Icon name="wand" class="size-5 text-violet-300" />Generate nodes</h2>
      <p class="mt-1 text-sm text-slate-400">Replaces the node list; missing universes are added.</p>
      <div class="mt-5 grid grid-cols-2 gap-4">
        <div><label class="label" for="g1">Number of nodes</label><input id="g1" type="number" min="1" max="63" class="input" bind:value={gen.count} /></div>
        <div><label class="label" for="g2">First address</label><input id="g2" type="number" min="1" max="63" class="input" bind:value={gen.first} /></div>
        <div><label class="label" for="g3">First universe</label><input id="g3" type="number" min="1" class="input" bind:value={gen.universe} /></div>
        <div><label class="label" for="g4">Nodes per universe</label><input id="g4" type="number" min="1" class="input" bind:value={gen.perUniverse} /></div>
        <div><label class="label" for="g5">LEDs per node</label><input id="g5" type="number" min="1" max="10" class="input" bind:value={gen.leds} /></div>
        <div><label class="label" for="g6">Name prefix</label><input id="g6" class="input" bind:value={gen.prefix} /></div>
      </div>
      <p class="mt-3 text-xs {genFits ? 'text-slate-500' : 'text-rose-300'}">
        {gen.perUniverse} × {gen.leds * 3} channels = {gen.perUniverse * gen.leds * 3} / 512 per universe ·
        addresses {gen.first}–{gen.first + gen.count - 1} (max 63)
      </p>
      <div class="mt-6 flex justify-end gap-2">
        <button class="btn-ghost" onclick={() => (genOpen = false)}>Cancel</button>
        <button class="btn-primary" onclick={generate} disabled={!genFits}><Icon name="wand" />Generate</button>
      </div>
    </div>
  </div>
{/if}

{#if surveyOpen}
  <SurveyModal onClose={() => (surveyOpen = false)}
               onPick={(r) => { if (model) Object.assign(model.radio, r); }} />
{/if}
{#if scanOpen}
  <ScanModal onClose={() => (scanOpen = false)} selected={model?.radio?.channel}
             onPick={model ? (ch) => { model.radio.channel = ch; toast(`Channel ${ch} set in the draft — the nodes must be reflashed for it.`); } : null} />
{/if}
{#if historyOpen}
  <HistoryModal active={original} onClose={() => (historyOpen = false)} onLoad={loadVersion} />
{/if}
