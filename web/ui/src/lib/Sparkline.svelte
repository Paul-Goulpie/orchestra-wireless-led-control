<script>
  // Area sparkline of the last values; `max` fixes the scale (else auto)
  let { values = [], max = null, color = '#a78bfa', height = 48, slots = 120 } = $props();
  const id = 'sp' + Math.random().toString(36).slice(2);

  let path = $derived.by(() => {
    if (values.length < 2) return { line: '', area: '' };
    const top = max ?? Math.max(1, ...values) * 1.15;
    const step = 100 / (slots - 1);
    const x0 = 100 - (values.length - 1) * step;
    const pts = values.map((v, i) => [x0 + i * step, height - (Math.min(v, top) / top) * (height - 2) - 1]);
    const line = pts.map(([x, y], i) => `${i ? 'L' : 'M'}${x.toFixed(2)},${y.toFixed(2)}`).join('');
    return { line, area: `${line}L100,${height}L${x0.toFixed(2)},${height}Z` };
  });
</script>

<svg viewBox="0 0 100 {height}" preserveAspectRatio="none" class="w-full" style="height:{height}px">
  <defs>
    <linearGradient id={id} x1="0" y1="0" x2="0" y2="1">
      <stop offset="0" stop-color={color} stop-opacity="0.35" />
      <stop offset="1" stop-color={color} stop-opacity="0" />
    </linearGradient>
  </defs>
  <path d={path.area} fill="url(#{id})" />
  <path d={path.line} fill="none" stroke={color} stroke-width="1.6" vector-effect="non-scaling-stroke" />
</svg>
