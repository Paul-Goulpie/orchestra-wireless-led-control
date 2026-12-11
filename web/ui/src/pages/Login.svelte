<script>
  import { api } from '../lib/api.js';
  import Icon from '../lib/Icon.svelte';
  let { setup = false, version = '', onDone } = $props();

  let password = $state('');
  let confirm = $state('');
  let error = $state('');
  let busy = $state(false);

  async function submit(e) {
    e.preventDefault();
    error = '';
    if (setup && password !== confirm) { error = 'The passwords do not match.'; return; }
    busy = true;
    try {
      await (setup ? api.setup(password) : api.login(password));
      await onDone();
    } catch (err) {
      error = err.message;
    } finally {
      busy = false;
    }
  }
</script>

<div class="grid min-h-dvh place-items-center px-4">
  <form onsubmit={submit} class="card w-full max-w-sm p-8">
    <div class="mb-8 flex flex-col items-center text-center">
      <img src="/favicon.svg" alt="" class="mb-4 size-14 drop-shadow-[0_0_24px_rgb(139_92_246/0.45)]" />
      <h1 class="text-xl font-semibold tracking-tight">Orchestra <span class="gradient-text">Gateway</span></h1>
      <p class="mt-1.5 text-sm text-slate-400">
        {setup ? 'First start: choose the administration password.' : 'Sign in to manage the gateway.'}
      </p>
    </div>

    <label class="label" for="pw">Password</label>
    <!-- svelte-ignore a11y_autofocus (single field page: focus it) -->
    <input id="pw" type="password" class="input" bind:value={password} autocomplete={setup ? 'new-password' : 'current-password'} required minlength={setup ? 6 : undefined} autofocus />
    {#if setup}
      <label class="label mt-4" for="pw2">Confirm password</label>
      <input id="pw2" type="password" class="input" bind:value={confirm} autocomplete="new-password" required />
      <p class="mt-2 text-xs text-slate-500">At least 6 characters. It can be changed later in Settings.</p>
    {/if}

    {#if error}
      <div class="mt-4 flex items-center gap-2 rounded-lg bg-rose-500/10 px-3 py-2 text-sm text-rose-200">
        <Icon name="alert" class="size-4 shrink-0" />{error}
      </div>
    {/if}

    <button class="btn-primary mt-6 w-full" disabled={busy}>
      <Icon name="lock" />{busy ? 'Please wait…' : setup ? 'Set password' : 'Sign in'}
    </button>
    <p class="mt-6 text-center text-[11px] text-slate-600">orchgateway-web {version}</p>
  </form>
</div>
