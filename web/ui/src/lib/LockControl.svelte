<script>
  // Show mode: locking is one click, unlocking asks for the password
  import { api } from './api.js';
  import { live } from './live.svelte.js';
  import { toast } from './toast.svelte.js';
  import Icon from './Icon.svelte';

  let { compact = false } = $props();
  let open = $state(false);
  let password = $state('');
  let busy = $state(false);

  async function lock() {
    try {
      await api.lock(true);
      live.locked = true;
      toast('Show mode on: configuration and tests are locked, blackout stays available.', 'ok');
    } catch (e) { toast(e.message, 'error'); }
  }

  async function unlock(e) {
    e.preventDefault();
    busy = true;
    try {
      await api.lock(false, password);
      live.locked = false;
      open = false;
      toast('Show mode off.', 'ok');
    } catch (err) { toast(err.message, 'error'); }
    finally { busy = false; password = ''; }
  }
</script>

{#if live.locked}
  <button onclick={() => (open = true)}
          class="flex items-center gap-2 rounded-xl border border-rose-400/40 bg-rose-500/15 text-rose-100 transition hover:bg-rose-500/25
                 {compact ? 'px-2.5 py-1.5 text-xs' : 'w-full px-3 py-2.5 text-sm'}">
    <Icon name="lock" class="size-4" /><span class="font-semibold">Show mode</span>{#if !compact}<span class="ml-auto text-xs opacity-70">locked</span>{/if}
  </button>
{:else}
  <button onclick={lock} title="Lock configuration changes and tests for the show"
          class="flex items-center gap-2 rounded-xl border border-white/[0.06] text-slate-400 transition hover:bg-white/[0.05] hover:text-slate-200
                 {compact ? 'px-2.5 py-1.5 text-xs' : 'w-full px-3 py-2.5 text-sm'}">
    <Icon name="unlock" class="size-4" />{compact ? 'Lock' : 'Lock for the show'}
  </button>
{/if}

{#if open}
  <div class="fixed inset-0 z-50 grid place-items-center bg-black/60 p-4 backdrop-blur-sm" role="presentation"
       onclick={(e) => e.target === e.currentTarget && !busy && (open = false)}>
    <form class="card w-full max-w-sm p-6" onsubmit={unlock}>
      <h2 class="flex items-center gap-2 text-lg font-semibold"><Icon name="unlock" class="size-5 text-violet-300" />Leave show mode?</h2>
      <p class="mt-1 text-sm text-slate-400">Configuration changes, test patterns, identify and scans will be possible again.</p>
      <label class="label mt-5" for="unlock-pw">Password</label>
      <!-- svelte-ignore a11y_autofocus -->
      <input id="unlock-pw" type="password" class="input" autocomplete="current-password" bind:value={password} autofocus />
      <div class="mt-6 flex justify-end gap-2">
        <button type="button" class="btn-ghost" onclick={() => (open = false)} disabled={busy}>Cancel</button>
        <button class="btn-primary" disabled={busy || !password}><Icon name="unlock" />Unlock</button>
      </div>
    </form>
  </div>
{/if}
