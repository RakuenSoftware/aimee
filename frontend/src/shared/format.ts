/* Compact token / count formatting: 4380809 -> "4.4M", 6250 -> "6.3k". */
export function fmtCompact(n: number): string {
  if (!Number.isFinite(n)) return '0';
  const abs = Math.abs(n);
  if (abs >= 1e9) return `${(n / 1e9).toFixed(1)}B`;
  if (abs >= 1e6) return `${(n / 1e6).toFixed(1)}M`;
  if (abs >= 1e3) return `${(n / 1e3).toFixed(1)}k`;
  return String(Math.round(n));
}

/* Human-readable duration: ms / s / m+s. */
export function fmtDuration(ms: number): string {
  if (!Number.isFinite(ms) || ms < 0) return '—';
  if (ms < 1000) return `${Math.round(ms)}ms`;
  const s = ms / 1000;
  if (s < 60) return `${s.toFixed(s < 10 ? 1 : 0)}s`;
  const m = Math.floor(s / 60);
  const rem = Math.round(s - m * 60);
  return `${m}m ${rem}s`;
}

/* USD cost: sub-cent shows "<$0.01", else two decimals (0 decimals >= $100). */
export function fmtUsd(n: number): string {
  if (!Number.isFinite(n) || n <= 0) return '$0.00';
  if (n < 0.01) return '<$0.01';
  return `$${n.toFixed(n < 100 ? 2 : 0)}`;
}

/** Friendly label from a snake_case key: "typed_facts_enabled" -> "Typed facts enabled". */
export function humanize(key: string): string {
  const s = key.replace(/_/g, ' ').trim();
  return s.charAt(0).toUpperCase() + s.slice(1);
}

const IDENT_RE = /^[a-z0-9][a-z0-9_-]*$/i;
const IDENT_DOT_RE = /^[a-z0-9][a-z0-9._-]*$/i;

export function isValidIdentifier(value: string, allowDot = false): boolean {
  return (allowDot ? IDENT_DOT_RE : IDENT_RE).test(value);
}
