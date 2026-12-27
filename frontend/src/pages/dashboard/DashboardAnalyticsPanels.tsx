import { memo, useMemo } from 'react';
import { DataTable, EmptyState, Panel } from '@rakuensoftware/smoothgui';
import type { Column } from '@rakuensoftware/smoothgui';
import {
  e,
  fmtCompact,
  fmtDuration,
  type Agent,
  type AuditSummary,
  type Delegation,
  type TokenAudit,
  type Trace,
} from './dashboardTypes';

/* ---- Derived-metric panels (all from server-incurred data) ---- */

/* A labeled horizontal bar row for compact distributions. */
function BarRow({ label, value, max, right, color }: {
  label: string; value: number; max: number; right: string; color: string;
}) {
  const pct = max > 0 ? Math.max(2, Math.round((value / max) * 100)) : 0;
  return (
    <div style={{ display: 'flex', alignItems: 'center', gap: 8, padding: '3px 10px', fontSize: 12 }}>
      <span style={{ width: 92, overflow: 'hidden', textOverflow: 'ellipsis', whiteSpace: 'nowrap', color: 'var(--sg-text-muted)' }} title={label}>{label}</span>
      <div style={{ flex: 1, background: 'var(--sg-surface-active)', borderRadius: 3, height: 10, overflow: 'hidden' }}>
        <div style={{ width: `${pct}%`, background: color, height: '100%' }} />
      </div>
      <span style={{ width: 62, textAlign: 'right', color: 'var(--sg-text-secondary)', fontVariantNumeric: 'tabular-nums' }}>{right}</span>
    </div>
  );
}

function percentile(sorted: number[], p: number): number {
  if (sorted.length === 0) return 0;
  const idx = Math.min(sorted.length - 1, Math.floor((p / 100) * sorted.length));
  return sorted[idx];
}

const GUARDRAIL_COLORS: Record<string, string> = {
  allow: 'var(--sg-success)',
  block: 'var(--sg-danger)',
  rewrite: 'var(--sg-warning)',
  approval_required: 'var(--sg-info)',
};

/* Guardrail Actions — verdict mix over the server's tool-action audit. */
export const GuardrailPanel = memo(function GuardrailPanel({ data }: { data: AuditSummary }) {
  const { counts, max } = useMemo(() => {
    const c: Record<string, number> = {
      allow: data.allow, block: data.block, rewrite: data.rewrite, approval_required: data.approval_required,
    };
    return { counts: c, max: Math.max(1, ...Object.values(c)) };
  }, [data]);
  return (
    <Panel title="Guardrail Actions" count={data.total}>
      {data.total === 0 ? <EmptyState message="No tool-action audit yet" inline /> : (
        <div style={{ padding: '8px 0' }}>
          {Object.keys(counts).map(v => (
            <BarRow key={v} label={v} value={counts[v]} max={max} right={String(counts[v])} color={GUARDRAIL_COLORS[v] || 'var(--sg-text-faint)'} />
          ))}
        </div>
      )}
    </Panel>
  );
});

/* Success by Agent — success rate + volume per delegate agent. */
export const SuccessByAgentPanel = memo(function SuccessByAgentPanel({ data }: { data: Delegation[] }) {
  const { rows, max } = useMemo(() => {
    const by = new Map<string, { ok: number; total: number }>();
    for (const d of data) {
      const c = by.get(d.agent) ?? { ok: 0, total: 0 };
      c.total++; if (d.success) c.ok++;
      by.set(d.agent, c);
    }
    const r = [...by.entries()].sort((a, b) => b[1].total - a[1].total);
    return { rows: r, max: Math.max(1, ...r.map(row => row[1].total)) };
  }, [data]);
  return (
    <Panel title="Success by Agent" count={rows.length}>
      {rows.length === 0 ? <EmptyState message="No delegations" inline /> : (
        <div style={{ padding: '8px 0' }}>
          {rows.map(([agent, c]) => {
            const rate = Math.round((c.ok / c.total) * 100);
            return <BarRow key={agent} label={agent} value={c.ok} max={max}
              right={`${rate}% · ${c.total}`} color={rate >= 80 ? 'var(--sg-success)' : rate >= 50 ? 'var(--sg-warning)' : 'var(--sg-danger)'} />;
          })}
        </div>
      )}
    </Panel>
  );
});

/* Latency by Role — p50 / p95 / max per role (from delegation latencies). */
interface LatencyRow {
  role: string;
  p50: number;
  p95: number;
  max: number;
  n: number;
}

const LATENCY_COLUMNS: Column<LatencyRow>[] = [
  { key: 'role', label: 'Role', render: r => e(r.role) },
  { key: 'p50', label: 'p50', align: 'right', render: r => fmtDuration(r.p50) },
  { key: 'p95', label: 'p95', align: 'right', render: r => fmtDuration(r.p95) },
  { key: 'max', label: 'max', align: 'right', render: r => fmtDuration(r.max) },
];

export const LatencyByRolePanel = memo(function LatencyByRolePanel({ data }: { data: Delegation[] }) {
  const rows = useMemo<LatencyRow[]>(() => {
    const by = new Map<string, number[]>();
    for (const d of data) {
      const a = by.get(d.role) ?? []; a.push(d.latency_ms); by.set(d.role, a);
    }
    return [...by.entries()].map(([role, lats]) => {
      const s = [...lats].sort((a, b) => a - b);
      return { role, p50: percentile(s, 50), p95: percentile(s, 95), max: s[s.length - 1], n: s.length };
    }).sort((a, b) => b.p95 - a.p95);
  }, [data]);
  return (
    <Panel title="Latency by Role" count={rows.length}>
      {rows.length === 0 ? <EmptyState message="No delegations" inline /> : (
        <DataTable columns={LATENCY_COLUMNS} rows={rows} rowKey={r => r.role} />
      )}
    </Panel>
  );
});

/* Top Tools — most-invoked tools from the tool-call trace stream. */
export const TopToolsPanel = memo(function TopToolsPanel({ data }: { data: Trace[] }) {
  const { rows, max } = useMemo(() => {
    const by = new Map<string, number>();
    for (const t of data) { if (t.tool_name) by.set(t.tool_name, (by.get(t.tool_name) || 0) + 1); }
    const r = [...by.entries()].sort((a, b) => b[1] - a[1]).slice(0, 12);
    return { rows: r, max: Math.max(1, ...r.map(row => row[1])) };
  }, [data]);
  return (
    <Panel title="Top Tools" count={rows.length}>
      {rows.length === 0 ? <EmptyState message="No tool calls traced" inline /> : (
        <div style={{ padding: '8px 0' }}>
          {rows.map(([tool, n]) => <BarRow key={tool} label={tool} value={n} max={max} right={String(n)} color="var(--sg-purple)" />)}
        </div>
      )}
    </Panel>
  );
});

/* Cost by Agent — realized token spend rolled up per agent (token_audit.tool_name). */
export const CostByAgentPanel = memo(function CostByAgentPanel({ data }: { data: TokenAudit[] }) {
  const { rows, max } = useMemo(() => {
    const by = new Map<string, number>();
    for (const r of data) {
      const k = r.tool_name || r.role || '—';
      by.set(k, (by.get(k) || 0) + (r.prompt_tokens || 0) + (r.completion_tokens || 0));
    }
    const r = [...by.entries()].sort((a, b) => b[1] - a[1]).slice(0, 12);
    return { rows: r, max: Math.max(1, ...r.map(row => row[1])) };
  }, [data]);
  return (
    <Panel title="Tokens by Agent" count={rows.length}>
      {rows.length === 0 ? <EmptyState message="No spend recorded" inline /> : (
        <div style={{ padding: '8px 0' }}>
          {rows.map(([agent, tok]) => <BarRow key={agent} label={agent} value={tok} max={max} right={fmtCompact(tok)} color="var(--sg-info)" />)}
        </div>
      )}
    </Panel>
  );
});

/* Cache Efficiency — cache-read share of input tokens (higher = cheaper reuse). */
export const CachePanel = memo(function CachePanel({ data }: { data: TokenAudit[] }) {
  const { prompt, cacheRead, cacheWrite, pct } = useMemo(() => {
    let p = 0;
    let cr = 0;
    let cw = 0;
    for (const r of data) {
      p += r.prompt_tokens || 0;
      cr += r.cache_read_tokens || 0;
      cw += r.cache_write_tokens || 0;
    }
    const denom = p + cr;
    return { prompt: p, cacheRead: cr, cacheWrite: cw, pct: denom > 0 ? Math.round((cr / denom) * 100) : 0 };
  }, [data]);
  return (
    <Panel title="Cache Efficiency">
      <div style={{ padding: 14, display: 'flex', flexDirection: 'column', gap: 10, fontSize: 12 }}>
        <div style={{ display: 'flex', alignItems: 'baseline', gap: 8 }}>
          <span style={{ fontSize: 30, fontWeight: 700, color: pct >= 50 ? 'var(--sg-success)' : pct >= 20 ? 'var(--sg-warning)' : 'var(--sg-text-faint)' }}>{pct}%</span>
          <span style={{ color: 'var(--sg-text-faint)' }}>cache-read share of input</span>
        </div>
        <div style={{ background: 'var(--sg-surface-active)', borderRadius: 4, height: 12, overflow: 'hidden' }}>
          <div style={{ width: `${pct}%`, background: 'var(--sg-success)', height: '100%' }} />
        </div>
        <table style={{ fontSize: 12, width: '100%' }}><tbody>
          <tr><td style={{ color: 'var(--sg-text-faint)' }}>Cache reads</td><td style={{ textAlign: 'right' }}>{fmtCompact(cacheRead)}</td></tr>
          <tr><td style={{ color: 'var(--sg-text-faint)' }}>Cache writes</td><td style={{ textAlign: 'right' }}>{fmtCompact(cacheWrite)}</td></tr>
          <tr><td style={{ color: 'var(--sg-text-faint)' }}>Fresh prompt</td><td style={{ textAlign: 'right' }}>{fmtCompact(prompt)}</td></tr>
        </tbody></table>
      </div>
    </Panel>
  );
});

/* Failures — recent unsuccessful delegations. */
const FAILURE_COLUMNS: Column<Delegation>[] = [
  { key: 'agent', label: 'Agent', render: d => e(d.agent) },
  { key: 'role', label: 'Role', render: d => e(d.role) },
  { key: 'turns', label: 'Turns', align: 'right', render: d => d.turns },
  { key: 'latency', label: 'Latency', align: 'right', render: d => fmtDuration(d.latency_ms) },
];

export const FailuresPanel = memo(function FailuresPanel({ data }: { data: Delegation[] }) {
  const { total, recent } = useMemo(() => {
    const fails = data.filter(d => !d.success);
    return { total: fails.length, recent: fails.slice(0, 20) };
  }, [data]);
  return (
    <Panel title="Failures" count={total}>
      {total === 0 ? <EmptyState message="No failed delegations 🎉" inline /> : (
        <DataTable columns={FAILURE_COLUMNS} rows={recent} rowKey={(_d, i) => i} />
      )}
    </Panel>
  );
});

/* Provider Mix — configured agents grouped by provider. */
export const ProviderMixPanel = memo(function ProviderMixPanel({ data }: { data: Agent[] }) {
  const { rows, max } = useMemo(() => {
    const by = new Map<string, number>();
    for (const a of data) by.set(a.provider || '—', (by.get(a.provider || '—') || 0) + 1);
    const r = [...by.entries()].sort((a, b) => b[1] - a[1]);
    return { rows: r, max: Math.max(1, ...r.map(row => row[1])) };
  }, [data]);
  return (
    <Panel title="Provider Mix" count={rows.length}>
      {rows.length === 0 ? <EmptyState message="No agents" inline /> : (
        <div style={{ padding: '8px 0' }}>
          {rows.map(([p, n]) => <BarRow key={p} label={p} value={n} max={max} right={String(n)} color="var(--sg-purple)" />)}
        </div>
      )}
    </Panel>
  );
});

/* Confidence by Role — average delegate self-reported confidence per role. */
export const ConfidenceByRolePanel = memo(function ConfidenceByRolePanel({ data }: { data: Delegation[] }) {
  const rows = useMemo(() => {
    const by = new Map<string, { sum: number; n: number }>();
    for (const d of data) {
      if (typeof d.confidence !== 'number') continue;
      const c = by.get(d.role) ?? { sum: 0, n: 0 };
      c.sum += d.confidence; c.n++;
      by.set(d.role, c);
    }
    return [...by.entries()].map(([role, c]) => ({ role, avg: Math.round(c.sum / c.n), n: c.n }))
      .sort((a, b) => b.avg - a.avg);
  }, [data]);
  return (
    <Panel title="Confidence" count={rows.length}>
      {rows.length === 0 ? <EmptyState message="No confidence data" inline /> : (
        <div style={{ padding: '8px 0' }}>
          {rows.map(r => (
            <BarRow key={r.role} label={r.role} value={r.avg} max={100}
              right={`${r.avg}% · ${r.n}`} color={r.avg >= 70 ? 'var(--sg-success)' : r.avg >= 40 ? 'var(--sg-warning)' : 'var(--sg-danger)'} />
          ))}
        </div>
      )}
    </Panel>
  );
});

/* ---- Main Dashboard component ---- */

/* Panel registry: id -> {title, render, defaultOn}. Users pick which panels show
 * (persisted per-browser in localStorage), so the dashboard is customizable. */
