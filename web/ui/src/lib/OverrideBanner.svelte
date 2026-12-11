<script>
  // Shown on every page while an override suspends the DMX output
  import { live } from './live.svelte.js';
  import { setBlackout, setPattern, stopIdentify } from './overrides.js';
  import Icon from './Icon.svelte';

  let ov = $derived(live.gateway?.override);
</script>

{#if ov && (ov.blackout || ov.pattern !== 'off' || ov.identify)}
  <div class="card mb-6 flex flex-wrap items-center gap-x-5 gap-y-2 border-amber-400/40 bg-amber-500/[0.08] px-4 py-3 text-sm">
    <Icon name="alert" class="size-5 shrink-0 text-amber-300" />
    {#if ov.blackout}
      <span class="flex items-center gap-2 font-semibold text-amber-100">Blackout — DMX output suspended
        <button class="btn-ghost !px-2.5 !py-1 text-xs" onclick={() => setBlackout(false)}><Icon name="power" class="size-3.5" />Release</button>
      </span>
    {/if}
    {#if ov.pattern !== 'off'}
      <span class="flex items-center gap-2 text-amber-100">Test pattern <b>{ov.pattern}</b>{#if ov.pattern_remaining_s} · {ov.pattern_remaining_s} s{/if}{#if ov.blackout} (under the blackout){/if}
        <button class="btn-ghost !px-2.5 !py-1 text-xs" onclick={() => setPattern('off', 0)}><Icon name="stop" class="size-3.5" />Stop</button>
      </span>
    {/if}
    {#if ov.identify}
      <span class="flex items-center gap-2 text-amber-100">Identifying node <b>#{ov.identify}</b> · {ov.identify_remaining_s} s
        <button class="btn-ghost !px-2.5 !py-1 text-xs" onclick={stopIdentify}><Icon name="stop" class="size-3.5" />Stop</button>
      </span>
    {/if}
  </div>
{/if}
