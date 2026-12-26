/* Compact token / count formatting: 4380809 -> "4.4M", 6250 -> "6.3k". */
export function fmtCompact(n: number): string {
  if (!Number.isFinite(n)) return '0';
  const abs = Math.abs(n);
  if (abs >= 1e9) return `${(n / 1e9).toFixed(1)}B`;
  if (abs >= 1e6) return `${(n / 1e6).toFixed(1)}M`;
  if (abs >= 1e3) return `${(n / 1e3).toFixed(1)}k`;
  return String(Math.round(n));
}

const IDENT_RE = /^[a-z0-9][a-z0-9_-]*$/i;
const IDENT_DOT_RE = /^[a-z0-9][a-z0-9._-]*$/i;

export function isValidIdentifier(value: string, allowDot = false): boolean {
  return (allowDot ? IDENT_DOT_RE : IDENT_RE).test(value);
}
