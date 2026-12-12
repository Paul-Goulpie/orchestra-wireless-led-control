<script>
  import { onMount } from 'svelte';
  import { api, setUnauthorizedHandler } from './lib/api.js';
  import { live, startLive, stopLive } from './lib/live.svelte.js';
  import Icon from './lib/Icon.svelte';
  import Toasts from './lib/Toasts.svelte';
  import OverrideBanner from './lib/OverrideBanner.svelte';
  import RadioTrialBanner from './lib/RadioTrialBanner.svelte';
  import LockControl from './lib/LockControl.svelte';
  import Login from './pages/Login.svelte';
  import Dashboard from './pages/Dashboard.svelte';
  import Config from './pages/Config.svelte';
  import Logs from './pages/Logs.svelte';
  import Settings from './pages/Settings.svelte';

  const pages = [
    { id: 'dashboard', label: 'Dashboard', icon: 'dashboard', component: Dashboard },
    { id: 'config', label: 'Configuration', icon: 'config', component: Config },
    { id: 'logs', label: 'Logs', icon: 'logs', component: Logs },
    { id: 'settings', label: 'Settings', icon: 'settings', component: Settings },
  ];

  let session = $state(null);   // { authenticated, setup_needed, version }
  let route = $state(currentRoute());
  let Page = $derived((pages.find((p) => p.id === route) ?? pages[0]).component);

  function currentRoute() {
    return location.hash.replace(/^#\/?/, '') || 'dashboard';
  }

  async function refreshSession() {
    session = await api.session();
    live.locked = !!session.locked;
    if (session.authenticated) startLive(authLost);
    else stopLive();
  }
  function authLost() {
    stopLive();
    session = { ...session, authenticated: false };
  }

  onMount(() => {
    setUnauthorizedHandler(authLost);
    refreshSession();
    const onHash = () => (route = currentRoute());
    addEventListener('hashchange', onHash);
    return () => removeEventListener('hashchange', onHash);
  });

  let statusLabel = $derived(!live.connected ? 'Connecting…' : live.online ? 'Gateway online' : 'Gateway offline');
  let statusClass = $derived(!live.connected ? 'bg-amber-400' : live.online ? 'bg-emerald-400 dot-live' : 'bg-rose-500');
</script>

<div class="aurora min-h-dvh">
  {#if session === null}
    <div class="grid min-h-dvh place-items-center text-sm text-slate-500">Loading…</div>
  {:else if !session.authenticated}
    <Login setup={session.setup_needed} version={session.version} onDone={refreshSession} />
  {:else}
    <div class="flex min-h-dvh">
      <!-- Sidebar (desktop) -->
      <aside class="sticky top-0 hidden h-dvh w-60 shrink-0 flex-col border-r border-white/[0.06] bg-ink-950/60 px-4 py-6 backdrop-blur-xl md:flex">
        <div class="mb-8 flex items-center gap-3 px-2">
          <img src="/favicon.svg" alt="" class="size-9" />
          <div>
            <div class="text-sm font-semibold tracking-tight">Orchestra</div>
            <div class="text-[11px] text-slate-500">Wireless LED gateway</div>
          </div>
        </div>
        <nav class="flex flex-col gap-1">
          {#each pages as p (p.id)}
            <a href="#/{p.id}"
               class="flex items-center gap-3 rounded-xl px-3 py-2.5 text-sm transition
                      {route === p.id ? 'bg-white/[0.07] text-white shadow-[inset_0_0_0_1px_rgb(255_255_255/0.06)]' : 'text-slate-400 hover:bg-white/[0.04] hover:text-slate-200'}">
              <Icon name={p.icon} class="size-[18px] {route === p.id ? 'text-violet-300' : ''}" />
              {p.label}
            </a>
          {/each}
        </nav>
        <div class="mt-auto mb-3"><LockControl /></div>
        <div class="rounded-xl border border-white/[0.06] bg-white/[0.02] p-3 text-xs">
          <div class="flex items-center gap-2 text-slate-300">
            <span class="size-2 rounded-full {statusClass}"></span>{statusLabel}
          </div>
          <div class="mt-1.5 text-slate-500">
            gateway {live.gateway?.version ?? '—'} · web {session.version}
          </div>
        </div>
      </aside>

      <!-- Content -->
      <main class="min-w-0 flex-1 px-4 pb-24 pt-5 md:px-8 md:pb-10 md:pt-8">
        <header class="mb-6 flex items-center justify-between gap-4 md:hidden">
          <div class="flex items-center gap-2.5">
            <img src="/favicon.svg" alt="" class="size-8" />
            <span class="font-semibold">Orchestra</span>
          </div>
          <div class="flex items-center gap-2">
            <LockControl compact />
            <span class="chip bg-white/[0.05] text-slate-300"><span class="size-2 rounded-full {statusClass}"></span><span class="hidden min-[400px]:inline">{statusLabel}</span></span>
          </div>
        </header>
        {#if live.connected && !live.online}
          <div class="card mb-6 flex items-start gap-3 border-rose-400/30 px-4 py-3 text-sm text-rose-100">
            <Icon name="alert" class="mt-0.5 size-4 shrink-0 text-rose-300" />
            <div>
              <div class="font-medium">The gateway is not answering.</div>
              <div class="text-rose-200/70">Is the orchgateway service running? ({live.error})</div>
            </div>
          </div>
        {/if}
        <RadioTrialBanner />
        <OverrideBanner />
        <Page />
      </main>
    </div>

    <!-- Bottom navigation (mobile) -->
    <nav class="fixed inset-x-0 bottom-0 z-40 grid grid-cols-4 border-t border-white/[0.06] bg-ink-950/85 pb-[env(safe-area-inset-bottom)] backdrop-blur-xl md:hidden">
      {#each pages as p (p.id)}
        <a href="#/{p.id}" class="flex flex-col items-center gap-1 py-2.5 text-[10px] {route === p.id ? 'text-violet-300' : 'text-slate-500'}">
          <Icon name={p.icon} class="size-5" />{p.label}
        </a>
      {/each}
    </nav>
  {/if}
  <Toasts />
</div>
