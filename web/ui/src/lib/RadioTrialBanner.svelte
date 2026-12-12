<script>
  // Shown on every page while a radio channel change waits for confirmation:
  // the gateway reverts it by itself when the countdown ends
  import { live } from './live.svelte.js';
  import { api } from './api.js';
  import { toast } from './toast.svelte.js';
  import Icon from './Icon.svelte';

  let radio = $derived(live.gateway?.radio);
  let trial = $derived(radio?.trial);
  let busy = $state(false);

  // Countdown between two status updates (1 s apart)
  let received = $state(0);
  let now = $state(Date.now());
  $effect(() => { if (trial) received = Date.now(); });
  $effect(() => {
    if (!trial) return;
    const t = setInterval(() => (now = Date.now()), 250);
    return () => clearInterval(t);
  });
  let left = $derived(trial ? Math.max(0, Math.ceil((trial.remaining_ms - (now - received)) / 1000)) : 0);

  // Presence on the new channel (restarts at the switch)
  let polled = $derived(live.nodes.filter((n) => n.poll !== false));
  let present = $derived(polled.filter((n) => n.uplink?.presence === 'present').length);
  let pollingOn = $derived((radio?.poll_interval_ms ?? 0) > 0 && polled.length > 0);

  async function act(confirm) {
    busy = true;
    try {
      const r = confirm ? await api.radioConfirm() : await api.radioRevert();
      toast(confirm ? 'Radio change kept: the nodes store the new channel.' : r.message, 'ok');
    } catch (e) {
      toast(e.message, 'error');
    } finally {
      busy = false;
    }
  }
</script>

{#if trial}
  <div class="card mb-6 flex flex-wrap items-center gap-x-5 gap-y-3 border-sky-400/40 bg-sky-500/[0.08] px-4 py-3 text-sm" data-trial>
    <Icon name="radio" class="size-5 shrink-0 text-sky-300" />
    <div class="min-w-0 flex-1">
      <div class="font-semibold text-sky-100">
        Radio moved to channel {radio.channel} · {radio.data_rate}
        <span class="font-normal text-sky-200/70">(from channel {trial.from_channel} · {trial.from_data_rate})</span>
      </div>
      <div class="text-sky-200/80">
        {#if trial.reverting}Going back to channel {trial.from_channel}…
        {:else if pollingOn}<b class="tabular-nums">{present}/{polled.length}</b> polled node(s) answering on the new channel.
        {:else}Presence polling is off: check that the lights still follow.{/if}
        {#if !trial.reverting}Reverted automatically in <b class="tabular-nums">{left} s</b> unless kept.{/if}
      </div>
    </div>
    {#if !trial.reverting}
      <div class="flex gap-2">
        <button class="btn-ghost !px-3 !py-1.5 text-xs" onclick={() => act(false)} disabled={busy}><Icon name="undo" class="size-3.5" />Revert now</button>
        <button class="btn-primary !px-3 !py-1.5 text-xs" onclick={() => act(true)} disabled={busy}><Icon name="check" class="size-3.5" />Keep channel {radio.channel}</button>
      </div>
    {/if}
  </div>
{/if}
