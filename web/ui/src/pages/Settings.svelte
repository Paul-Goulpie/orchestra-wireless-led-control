<script>
  import { api } from '../lib/api.js';
  import { live, stopLive } from '../lib/live.svelte.js';
  import { toast } from '../lib/toast.svelte.js';
  import Icon from '../lib/Icon.svelte';

  let current = $state('');
  let next = $state('');
  let confirm = $state('');
  let busy = $state(false);

  async function change(e) {
    e.preventDefault();
    if (next !== confirm) { toast('The new passwords do not match.', 'error'); return; }
    busy = true;
    try {
      await api.changePassword(current, next);
      toast('Password changed. Other sessions were signed out.', 'ok');
      current = next = confirm = '';
    } catch (err) {
      toast(err.message, 'error');
    } finally {
      busy = false;
    }
  }

  async function logout() {
    await api.logout().catch(() => {});
    stopLive();
    location.reload();
  }
</script>

<div class="mb-6">
  <h1 class="text-2xl font-semibold tracking-tight">Settings</h1>
  <p class="mt-1 text-sm text-slate-400">Access to this web interface.</p>
</div>

<div class="grid max-w-4xl gap-4 lg:grid-cols-2">
  <form class="card p-5" onsubmit={change}>
    <div class="card-title mb-4 flex items-center gap-1.5"><Icon name="lock" class="size-3.5" />Change password</div>
    <label class="label" for="c">Current password</label>
    <input id="c" type="password" class="input" bind:value={current} autocomplete="current-password" required />
    <label class="label mt-4" for="n">New password</label>
    <input id="n" type="password" class="input" bind:value={next} autocomplete="new-password" minlength="6" required />
    <label class="label mt-4" for="n2">Confirm new password</label>
    <input id="n2" type="password" class="input" bind:value={confirm} autocomplete="new-password" required />
    <button class="btn-primary mt-5" disabled={busy}>Change password</button>
  </form>

  <div class="flex flex-col gap-4">
    <div class="card p-5">
      <div class="card-title mb-4">Session</div>
      <button class="btn-danger" onclick={logout}><Icon name="logout" />Sign out</button>
    </div>
    <div class="card p-5 text-sm">
      <div class="card-title mb-4">About</div>
      <dl class="grid grid-cols-2 gap-3">
        <div><dt class="text-xs text-slate-500">Gateway</dt><dd>{live.gateway?.version ?? '—'}</dd></div>
        <div><dt class="text-xs text-slate-500">Configuration file</dt><dd class="font-mono text-xs">{live.gateway?.config_path ?? '—'}</dd></div>
        <div><dt class="text-xs text-slate-500">Board</dt><dd>{live.host?.model || '—'}</dd></div>
        <div><dt class="text-xs text-slate-500">Hostname</dt><dd>{live.host?.hostname ?? '—'}</dd></div>
      </dl>
      <p class="mt-4 text-xs leading-relaxed text-slate-500">
        Forgot the password? On the gateway: <code class="text-slate-300">sudo orchgateway-web -set-password</code>
        then <code class="text-slate-300">sudo systemctl restart orchgateway-web</code>.
      </p>
    </div>
  </div>
</div>
