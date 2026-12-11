// Line diff (LCS) between two texts, with unchanged runs collapsed to
// `context` lines around changes.

export function lineDiff(a, b, context = 3) {
  const A = a.split('\n'), B = b.split('\n');
  const n = A.length, m = B.length;
  // LCS lengths, suffix table (rows of Uint16Array: configs stay < 65k lines)
  const L = Array.from({ length: n + 1 }, () => new Uint16Array(m + 1));
  for (let i = n - 1; i >= 0; i--)
    for (let j = m - 1; j >= 0; j--)
      L[i][j] = A[i] === B[j] ? L[i + 1][j + 1] + 1 : Math.max(L[i + 1][j], L[i][j + 1]);

  const ops = [];
  let i = 0, j = 0;
  while (i < n || j < m) {
    if (i < n && j < m && A[i] === B[j]) { ops.push({ t: ' ', s: A[i], a: ++i, b: ++j }); }
    else if (i < n && (j >= m || L[i + 1][j] >= L[i][j + 1])) { ops.push({ t: '-', s: A[i], a: ++i }); }
    else { ops.push({ t: '+', s: B[j], b: ++j }); }
  }

  // collapse long unchanged runs
  const keep = ops.map(() => false);
  ops.forEach((o, k) => {
    if (o.t !== ' ') for (let d = -context; d <= context; d++) if (ops[k + d]) keep[k + d] = true;
  });
  const out = [];
  let skipped = 0;
  ops.forEach((o, k) => {
    if (keep[k]) {
      if (skipped) out.push({ t: '…', s: `${skipped} unchanged line${skipped > 1 ? 's' : ''}` });
      skipped = 0;
      out.push(o);
    } else skipped++;
  });
  if (skipped && out.length) out.push({ t: '…', s: `${skipped} unchanged line${skipped > 1 ? 's' : ''}` });
  const added = ops.filter((o) => o.t === '+').length, removed = ops.filter((o) => o.t === '-').length;
  return { lines: out, added, removed };
}

export const pretty = (t) => { try { return JSON.stringify(JSON.parse(t), null, 2); } catch { return t; } };
