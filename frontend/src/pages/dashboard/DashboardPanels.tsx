import { memo } from 'react';
import { Badge, DataTable, EmptyState, Panel, StatusDot } from '@rakuensoftware/smoothgui';
import type { Column } from '@rakuensoftware/smoothgui';
import {
  e,
  fmtCompact,
  fmtDuration,
  fmtUsd,
  planVariant,
  type Agent,
  type DashData,
  type DashboardAlert,
  type Delegation,
  type LspStatus,
  type MemoryStat,
  type Metric,
  type OnboardReport,
  type OnboardStep,
  type Plan,
  type Session,
  type TokenAudit,
  type Trace,
} from './dashboardTypes';

export * from './dashboardTypes';
export * from './DashboardAnalyticsPanels';

/* ---- Panels ---- */

const DELEGATION_COLUMNS: Column<Delegation>[] = [
  { key: 'agent', label: 'Agent', render: r => e(r.agent) },
  { key: 'role', label: 'Role', render: r => e(r.role) },
  {
    key: 'status', label: 'Status',
    render: r => <Badge label={r.success ? 'OK' : 'ERR'} variant={r.success ? 'success' : 'error'} />,
  },
  { key: 'turns', label: 'Turns', align: 'right', render: r => r.turns },
  { key: 'tools', label: 'Tools', align: 'right', render: r => r.tool_calls },
  { key: 'latency', label: 'Latency', align: 'right', render: r => <span title={`${r.latency_ms}ms`}>{fmtDuration(r.latency_ms)}</span> },
];

export const DelegationsPanel = memo(function DelegationsPanel({ data }: { data: Delegation[] }) {
  return (
    <Panel title="Delegations" count={data.length}>
      <DataTable columns={DELEGATION_COLUMNS} rows={data} rowKey={(_r, i) => i} />
    </Panel>
  );
});

const METRIC_COLUMNS: Column<Metric>[] = [
  { key: 'role', label: 'Role', render: r => e(r.role) },
  { key: 'total', label: 'Total', align: 'right', render: r => r.total },
  { key: 'ok', label: 'OK', align: 'right', render: r => r.successes },
  { key: 'avglat', label: 'Avg Lat', align: 'right', render: r => <span title={`${r.avg_latency_ms}ms`}>{fmtDuration(r.avg_latency_ms)}</span> },
  { key: 'tokens', label: 'Tokens', align: 'right', render: r => <span title={`${r.tokens} tokens`}>{fmtCompact(r.tokens)}</span> },
];

export const MetricsPanel = memo(function MetricsPanel({ data }: { data: Metric[] }) {
  return (
    <Panel title="Metrics">
      <DataTable columns={METRIC_COLUMNS} rows={data} rowKey={(_r, i) => i} />
    </Panel>
  );
});

const PLAN_COLUMNS: Column<Plan>[] = [
  { key: 'id', label: 'ID', align: 'right', render: r => r.id },
  { key: 'agent', label: 'Agent', render: r => e(r.agent) },
  { key: 'status', label: 'Status', render: r => <Badge label={r.status} variant={planVariant(r.status)} /> },
  { key: 'steps', label: 'Steps', align: 'right', render: r => `${r.done_steps}/${r.total_steps}` },
  { key: 'task', label: 'Task', render: r => e(r.task.substring(0, 60)) },
];

export const PlansPanel = memo(function PlansPanel({ data }: { data: Plan[] }) {
  return (
    <Panel title="Execution Plans">
      <DataTable columns={PLAN_COLUMNS} rows={data} rowKey={(_r, i) => i} />
    </Panel>
  );
});

const TRACE_COLUMNS: Column<Trace>[] = [
  { key: 'turn', label: 'Turn', align: 'right', render: r => r.turn },
  { key: 'tool', label: 'Tool', render: r => e(r.tool_name ?? '--') },
  { key: 'dir', label: 'Dir', render: r => e(r.direction) },
];

export const TracesPanel = memo(function TracesPanel({ data }: { data: Trace[] }) {
  return (
    <Panel title="Traces">
      <DataTable columns={TRACE_COLUMNS} rows={data} rowKey={(_r, i) => i} />
    </Panel>
  );
});

const MEMORY_COLUMNS: Column<MemoryStat>[] = [
  {
    key: 'tier', label: 'Tier',
    render: r => (
      <>
        {r.tier === null ? 'Unavailable' : e(r.tier)}
        {r.functional_name ? (
          <span style={{ color: 'var(--sg-text-pale)', marginLeft: '6px' }}>{e(r.functional_name)}</span>
        ) : null}
      </>
    ),
  },
  { key: 'kind', label: 'Kind', render: r => e(r.kind) },
  { key: 'count', label: 'Count', align: 'right', render: r => r.count },
];

export const CodeIndexPanel = memo(function CodeIndexPanel({ data }: { data: DashData }) {
  const stats = data.codeIndex;
  return <Panel title="Code index">
    <div style={{ padding: '12px', fontSize: '12px', color: 'var(--sg-text-pale)' }}>
      {stats ? <div>{stats.projects} repositories · {stats.files} files · {stats.definitions} definitions · {stats.embeddings} embedded files</div>
        : <div>Code index statistics unavailable.</div>}
      <div style={{ marginTop: '8px' }}>Graph fusion: {data.graphFusion === null ? 'unavailable' : data.graphFusion ? 'on' : 'off'}</div>
    </div>
  </Panel>;
});

export const AlertsBanner = memo(function AlertsBanner({ alerts }: { alerts: DashboardAlert[] }) {
  if (!alerts.length) return null;
  return (
    <div role="alert" style={{ display: 'flex', flexDirection: 'column', gap: 6, padding: '8px 16px 0', flexShrink: 0 }}>
      {alerts.map(a => {
        const isError = a.severity === 'error';
        const border = isError ? 'var(--sg-danger)' : 'var(--sg-warning)';
        return (
          <div
            key={a.id}
            style={{
              display: 'flex', alignItems: 'flex-start', gap: 10, padding: '8px 12px',
              borderRadius: 6, border: `1px solid ${border}`, background: 'var(--sg-surface)',
              fontSize: 12,
            }}
          >
            <Badge label={isError ? 'ERROR' : 'DEGRADED'} variant={isError ? 'error' : 'warning'} />
            <div style={{ minWidth: 0, flex: 1 }}>
              <div style={{ fontWeight: 600, color: 'var(--sg-text)' }}>{a.title}</div>
              <div style={{ color: 'var(--sg-text-muted)', marginTop: 2 }}>{a.message}</div>
              {a.detail ? (
                <div style={{ color: 'var(--sg-text-pale)', marginTop: 2, fontFamily: 'monospace', fontSize: 11, wordBreak: 'break-word' }}>
                  {a.detail}
                </div>
              ) : null}
            </div>
          </div>
        );
      })}
    </div>
  );
});

export const MemoryPanel = memo(function MemoryPanel({ data, error }: { data: MemoryStat[]; error?: string | null }) {
  return (
    <Panel title="Memory">
      {error ? (
        <div style={{ padding: '12px', color: 'var(--sg-warning)', fontSize: '12px' }}>
          <div style={{ fontWeight: 600 }}>Memory module offline</div>
          <div style={{ color: 'var(--sg-text-pale)', marginTop: 4 }}>{error}</div>
        </div>
      ) : data.length === 0 ? (
        <div style={{ padding: '12px', color: 'var(--sg-text-pale)', fontSize: '12px' }}>
          No memories recorded
        </div>
      ) : (
        <DataTable columns={MEMORY_COLUMNS} rows={data} rowKey={(_r, i) => i} />
      )}
    </Panel>
  );
});

/* Cost / Token spend — realized spend rolled up per role, plus a headline total. */
type CostRow = [string, { tokens: number; cost: number; calls: number }];

const COST_COLUMNS: Column<CostRow>[] = [
  { key: 'role', label: 'Role', render: ([role]) => e(role) },
  { key: 'calls', label: 'Calls', align: 'right', render: ([, v]) => v.calls },
  { key: 'tokens', label: 'Tokens', align: 'right', render: ([, v]) => fmtCompact(v.tokens) },
  { key: 'cost', label: 'Cost', align: 'right', render: ([, v]) => fmtUsd(v.cost) },
];

export const CostPanel = memo(function CostPanel({ data }: { data: TokenAudit[] }) {
  const totalCost = data.reduce((n, r) => n + (r.estimated_cost_usd || 0), 0);
  const totalTokens = data.reduce(
    (n, r) => n + (r.prompt_tokens || 0) + (r.completion_tokens || 0), 0);
  // Roll up per role so the table stays compact regardless of tool cardinality.
  const byRole = new Map<string, { tokens: number; cost: number; calls: number }>();
  for (const r of data) {
    const key = r.role || r.tool_name || '—';
    const cur = byRole.get(key) ?? { tokens: 0, cost: 0, calls: 0 };
    cur.tokens += (r.prompt_tokens || 0) + (r.completion_tokens || 0);
    cur.cost += r.estimated_cost_usd || 0;
    cur.calls += r.call_count || 0;
    byRole.set(key, cur);
  }
  const rows = [...byRole.entries()].sort((a, b) => b[1].tokens - a[1].tokens);
  return (
    <Panel title="Cost / Tokens" count={rows.length}>
      {data.length === 0 ? (
        <EmptyState message="No realized spend recorded" inline />
      ) : (
        <div style={{ display: 'flex', flexDirection: 'column', height: '100%' }}>
          <div style={{ display: 'grid', gridTemplateColumns: '1fr 1fr', gap: '8px', padding: '8px 10px' }}>
            <div style={{ padding: '8px', border: '1px solid var(--sg-border-light)', borderRadius: '6px', background: 'var(--sg-surface-alt)' }}>
              <div style={{ color: 'var(--sg-text-faint)', fontSize: '11px' }}>Total tokens</div>
              <div style={{ color: 'var(--sg-text)', fontSize: '18px', fontWeight: 600 }}>{fmtCompact(totalTokens)}</div>
            </div>
            <div style={{ padding: '8px', border: '1px solid var(--sg-border-light)', borderRadius: '6px', background: 'var(--sg-surface-alt)' }}>
              <div style={{ color: 'var(--sg-text-faint)', fontSize: '11px' }}>Realized cost</div>
              <div style={{ color: 'var(--sg-text)', fontSize: '18px', fontWeight: 600 }}>{fmtUsd(totalCost)}</div>
            </div>
          </div>
          <div style={{ flex: 1, overflow: 'auto' }}>
            <DataTable columns={COST_COLUMNS} rows={rows} rowKey={([role]) => role} />
          </div>
        </div>
      )}
    </Panel>
  );
});

/* Active Sessions — live chat/agent sessions (title, working dir, last activity). */
const SESSION_COLUMNS: Column<Session>[] = [
  { key: 'title', label: 'Title', render: s => e(s.title || '(untitled)') },
  {
    key: 'cwd', label: 'Working dir', width: 140,
    render: s => (
      <span style={{ display: 'block', color: 'var(--sg-text-hint)', maxWidth: 140, overflow: 'hidden', textOverflow: 'ellipsis', whiteSpace: 'nowrap' }} title={s.cwd}>
        {e(shortenPath(s.cwd))}
      </span>
    ),
  },
  {
    key: 'last_active', label: 'Last active',
    render: s => <span style={{ whiteSpace: 'nowrap', color: 'var(--sg-text-hint)' }}>{e((s.last_active || '').replace('T', ' ').slice(0, 16))}</span>,
  },
];

export const SessionsPanel = memo(function SessionsPanel({ data }: { data: Session[] }) {
  return (
    <Panel title="Active Sessions" count={data.length}>
      {data.length === 0 ? (
        <EmptyState message="No active sessions" inline />
      ) : (
        <DataTable columns={SESSION_COLUMNS} rows={data} rowKey={(s, i) => s.id ?? i} />
      )}
    </Panel>
  );
});

function shortenPath(p: string): string {
  if (!p) return '';
  const parts = p.split('/').filter(Boolean);
  return parts.length <= 2 ? p : '…/' + parts.slice(-2).join('/');
}

export const LspPanel = memo(function LspPanel({ data }: { data: LspStatus }) {
  const statusColor = data.errors > 0 ? 'var(--sg-danger-light)' : data.warnings > 0 ? 'var(--sg-warning)' : 'var(--sg-success)';
  const statusLabel = data.errors > 0 ? 'Errors' : data.warnings > 0 ? 'Warnings' : 'Healthy';

  return (
    <Panel title="LSP Health" count={data.active_servers}>
      {data.active_servers === 0 ? (
        <div style={{ padding: '16px', color: 'var(--sg-text-faint)', fontSize: '12px' }}>
          No active LSP servers
        </div>
      ) : (
        <div style={{ padding: '12px', display: 'flex', flexDirection: 'column', gap: '8px' }}>
          <div style={{ display: 'flex', alignItems: 'center', gap: '6px' }}>
            <StatusDot color={statusColor} />
            <span style={{ fontSize: '12px', color: statusColor, fontWeight: 600 }}>{statusLabel}</span>
          </div>
          <table style={{ fontSize: '12px', width: '100%', borderCollapse: 'collapse' }}>
            <tbody>
              <tr>
                <td style={{ color: 'var(--sg-text-faint)', padding: '2px 8px 2px 0' }}>Active servers</td>
                <td style={{ color: 'var(--sg-border-medium)', textAlign: 'right' }}>{data.active_servers}</td>
              </tr>
              <tr>
                <td style={{ color: 'var(--sg-text-faint)', padding: '2px 8px 2px 0' }}>Errors</td>
                <td style={{ color: data.errors > 0 ? 'var(--sg-danger-light)' : 'var(--sg-border-medium)', textAlign: 'right', fontWeight: data.errors > 0 ? 600 : 400 }}>
                  {data.errors}
                </td>
              </tr>
              <tr>
                <td style={{ color: 'var(--sg-text-faint)', padding: '2px 8px 2px 0' }}>Warnings</td>
                <td style={{ color: data.warnings > 0 ? 'var(--sg-warning)' : 'var(--sg-border-medium)', textAlign: 'right', fontWeight: data.warnings > 0 ? 600 : 400 }}>
                  {data.warnings}
                </td>
              </tr>
            </tbody>
          </table>
        </div>
      )}
    </Panel>
  );
});

function agentEnabledDot(enabled: boolean | undefined): string {
  return enabled ? 'var(--sg-success)' : 'var(--sg-text-hint)';
}

const AGENT_COLUMNS: Column<Agent>[] = [
  {
    key: 'enabled', label: '',
    render: a => (
      <span title={a.enabled ? 'enabled' : 'disabled'}>
        <StatusDot color={agentEnabledDot(a.enabled)} />
      </span>
    ),
  },
  { key: 'name', label: 'Name', render: a => e(a.name) },
  { key: 'provider', label: 'Provider', render: a => e(a.provider) || '—' },
  { key: 'model', label: 'Model', render: a => e(a.model) || '—' },
  {
    key: 'roles', label: 'Roles',
    render: a => (
      <span title={(a.roles ?? []).join(', ')}>
        {a.roles && a.roles.length > 0 ? e(a.roles.join(', ')) : '—'}
      </span>
    ),
  },
];

export const ModelsPanel = memo(function ModelsPanel({ data }: { data: Agent[] }) {
  return (
    <Panel title="Models" count={data.length}>
      {data.length === 0 ? (
        <div style={{ padding: '12px', color: 'var(--sg-text-pale)', fontSize: '12px' }}>
          No models configured
        </div>
      ) : (
        <DataTable columns={AGENT_COLUMNS} rows={data} rowKey={(_a, i) => i} />
      )}
    </Panel>
  );
});

export const OnboardPanel = memo(function OnboardPanel({ data }: { data: OnboardReport | null }) {
  if (!data) {
    return (
      <Panel title="Readiness">
        <div style={{ padding: '12px', fontSize: '12px', color: 'var(--sg-text-faint)' }}>
          Onboard report unavailable.
        </div>
      </Panel>
    );
  }
  const stepColor = (s: OnboardStep['status']): string => {
    switch (s) {
      case 'ok':
        return 'var(--sg-success)';
      case 'warn':
        return 'var(--sg-warning)';
      case 'error':
        return 'var(--sg-danger-light)';
      case 'skipped':
      default:
        return 'var(--sg-text-pale)';
    }
  };
  const readyColor = data.ready ? 'var(--sg-success)' : 'var(--sg-danger-light)';
  return (
    <Panel title="Readiness" count={data.ready ? 1 : 0}>
      <div style={{ padding: '12px', display: 'flex', flexDirection: 'column', gap: '10px', fontSize: '12px' }}>
        <div style={{ display: 'flex', alignItems: 'center', gap: '8px' }}>
          <span style={{ color: 'var(--sg-text-faint)' }}>Ready:</span>
          <span style={{ color: readyColor, fontWeight: 600 }}>{data.ready ? 'yes' : 'no'}</span>
          <span style={{ color: 'var(--sg-text-pale)', marginLeft: 'auto' }}>
            {Math.round(data.elapsed_ms)}&thinsp;ms
          </span>
        </div>
        <table style={{ fontSize: '12px', width: '100%', borderCollapse: 'collapse' }}>
          <tbody>
            {data.steps.map((s, i) => (
              <tr key={`${s.step}-${i}`}>
                <td style={{ color: 'var(--sg-text-faint)', padding: '2px 8px 2px 0' }}>{e(s.step)}
                  {s.message && <div style={{ fontSize: '11px', marginTop: '3px' }}>{s.message}</div>}
                </td>
                <td style={{ color: stepColor(s.status), textAlign: 'right', fontWeight: 600 }}>
                  {s.status === 'skipped' && s.step === 'delegations' ? 'idle' : e(s.status)}
                  {(s.warnings || s.errors) ? (
                    <span style={{ color: 'var(--sg-text-pale)', fontWeight: 400, marginLeft: '6px' }}>
                      (w={s.warnings ?? 0}, e={s.errors ?? 0})
                    </span>
                  ) : null}
                </td>
              </tr>
            ))}
          </tbody>
        </table>
        {data.next_actions.length > 0 && (
          <div style={{ display: 'flex', flexDirection: 'column', gap: '4px' }}>
            <div style={{ color: 'var(--sg-text-faint)', fontSize: '11px' }}>Next actions</div>
            {data.next_actions.slice(0, 3).map((a, i) => (
              <div
                key={`action-${i}`}
                style={{
                  padding: '6px 8px',
                  borderRadius: '4px',
                  background: data.ready ? 'var(--sg-success-bg)' : 'var(--sg-danger-bg)',
                  border: `1px solid ${data.ready ? 'var(--sg-success-bg)' : 'var(--sg-danger-bg)'}`,
                  color: 'var(--sg-text-muted)',
                }}
                title={a}
              >
                {e(a)}
              </div>
            ))}
          </div>
        )}
      </div>
    </Panel>
  );
});

