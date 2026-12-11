<script>
  import { toasts } from './toast.svelte.js';
  import Icon from './Icon.svelte';
  const style = {
    info: 'border-violet-400/30 text-violet-100',
    ok: 'border-emerald-400/30 text-emerald-100',
    error: 'border-rose-400/40 text-rose-100',
  };
</script>

<div class="pointer-events-none fixed bottom-20 right-4 z-50 flex w-[min(24rem,calc(100vw-2rem))] flex-col gap-2 md:bottom-4">
  {#each toasts as t (t.id)}
    <div class="card pointer-events-auto flex items-start gap-2.5 px-4 py-3 text-sm {style[t.kind]}">
      <Icon name={t.kind === 'error' ? 'alert' : 'check'} class="mt-0.5 size-4 shrink-0" />
      <span class="whitespace-pre-line">{t.message}</span>
    </div>
  {/each}
</div>
