import type { BadgeVariant } from '@rakuensoftware/smoothgui';

export interface Delegation {
  agent: string;
  role: string;
  success: boolean;
  turns: number;
  tool_calls: number;
  latency_ms: number;
  confidence?: number;
}

export interface Metric {
  role: string;
  total: number;
  successes: number;
  avg_latency_ms: number;
  tokens: number;
}

export interface Trace {
  turn: number;
  tool_name?: string;
  direction: string;
}

export interface MemoryStat {
  tier: string | null;
  functional_name?: string;
  kind: string;
  count: number;
}

export interface Plan {
  id: number;
  agent: string;
  status: string;
  done_steps: number;
  total_steps: number;
  task: string;
}

export interface LogEntry {
  timestamp: string;
  source: string;
  who: string;
  what: string;
  detail: string;
}

export interface LspStatus {
  errors: number;
  warnings: number;
  active_servers: number;
}

// The server-hosted dashboard reports the configured agent roster (from
// `server_agent_list_json`), not a live presence feed — so these are provider
// config rows, keyed on `enabled`, not heartbeat/slot state.
export interface Agent {
  name: string;
  provider?: string;
  model?: string;
  enabled?: boolean;
  tools_enabled?: boolean;
  roles?: string[];
  personas?: string[];
}

export interface TokenAudit {
  tool_name: string;
  role: string;
  prompt_tokens: number;
  completion_tokens: number;
  cache_write_tokens: number;
  cache_read_tokens: number;
  estimated_cost_usd: number;
  call_count: number;
  last_seen: string;
}

export interface Decision {
  id: number;
  options: string;
  chosen: string;
  rationale: string;
  outcome: string;
  created_at: string;
}

export interface Session {
  id: string;
  title: string;
  cwd: string;
  created_at: string;
  last_active: string;
}

// Verdict-mix counts over the WHOLE audit ledger (server-aggregated in
// dashboard.all as `audit_summary`), so the Guardrail pane is not sample-capped.
export interface AuditSummary {
  total: number;
  allow: number;
  block: number;
  rewrite: number;
  approval_required: number;
  other: number;
}

export interface OnboardStep {
  step: string;
  status: 'ok' | 'warn' | 'error' | 'skipped';
  warnings?: number;
  errors?: number;
  message?: string;
}

export interface OnboardReport {
  version: string;
  ready: boolean;
  elapsed_ms: number;
  steps: OnboardStep[];
  next_actions: string[];
}

/* One server-incurred tool-action guardrail verdict (the per-row audit ledger the
 * server sends as `audit`; `auditSummary` is its aggregate). */
export interface AuditRow {
  ts: string;
  kind: string;
  actor: string;
  tool: string;
  mode?: string;
  reason_code?: string;
  verdict: string;
  task_id?: number;
}

export interface CodeStats {
  projects: number;
  files: number;
  definitions: number;
  embeddings: number;
}

export interface DashboardAlert {
  id: string;
  severity: 'warning' | 'error' | 'info' | string;
  component: string;
  title: string;
  message: string;
  detail?: string;
}

export interface DashData {
  codeIndex: CodeStats | null;
  graphFusion: boolean | null;
  delegations: Delegation[];
  metrics: Metric[];
  traces: Trace[];
  memory: MemoryStat[];
  memoryError: string | null;
  alerts: DashboardAlert[];
  plans: Plan[];
  logs: LogEntry[];
  lsp: LspStatus | null;
  agents: Agent[];
  onboard: OnboardReport | null;
  tokenAudit: TokenAudit[];
  decisions: Decision[];
  sessions: Session[];
  audit: AuditRow[];
  auditSummary: AuditSummary;
}

/* The server (`dashboard.all`) returns some fields in shapes the panels can't
 * consume directly: `memory_stats` is an object whose per-kind rows live under
 * `tier_kinds`, `onboard` may be an `{error}` stub, and `agents` is the config
 * roster. `RawDashboard` types that wire payload; `toDashData` normalizes it. */
export interface RawMemoryStats {
  code_index?: CodeStats;
  graph_fusion_enabled?: boolean;
  tier_kinds?: MemoryStat[] | null;
  kinds?: { kind: string; count: number }[] | null;
  tiers?: unknown;
  scopes?: unknown;
  error?: string;
}

export interface RawDashboard {
  delegations?: Delegation[];
  metrics?: Metric[];
  traces?: Trace[];
  memory_stats?: RawMemoryStats | MemoryStat[];
  alerts?: DashboardAlert[];
  plans?: Plan[];
  logs?: LogEntry[];
  lsp?: LspStatus;
  agents?: Agent[];
  onboard?: (OnboardReport & { error?: string }) | { error: string };
  token_audit?: TokenAudit[];
  decisions?: Decision[];
  sessions?: Session[];
  audit?: AuditRow[];
  audit_summary?: AuditSummary;
}

/* ---- Helpers ---- */

export function e(s: unknown): string {
  if (s == null) return '';
  return String(s)
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;');
}

export function planVariant(status: string): BadgeVariant {
  if (status === 'done') return 'success';
  if (status === 'failed') return 'error';
  return 'running';
}

/* Human-readable duration. Raw milliseconds (e.g. "127428ms") read as broken for
 * multi-second LLM delegations, so format as ms / s / m+s. */
export function fmtDuration(ms: number): string {
  if (!Number.isFinite(ms) || ms < 0) return '—';
  if (ms < 1000) return `${Math.round(ms)}ms`;
  const s = ms / 1000;
  if (s < 60) return `${s.toFixed(s < 10 ? 1 : 0)}s`;
  const m = Math.floor(s / 60);
  const rem = Math.round(s - m * 60);
  return `${m}m ${rem}s`;
}

/* Compact token / count formatting: 4380809 -> "4.4M", 6250 -> "6.3k". */
export function fmtCompact(n: number): string {
  if (!Number.isFinite(n)) return '0';
  const abs = Math.abs(n);
  if (abs >= 1e9) return `${(n / 1e9).toFixed(1)}B`;
  if (abs >= 1e6) return `${(n / 1e6).toFixed(1)}M`;
  if (abs >= 1e3) return `${(n / 1e3).toFixed(1)}k`;
  return String(Math.round(n));
}

/* USD cost: sub-cent shows "<$0.01", else two decimals. */
export function fmtUsd(n: number): string {
  if (!Number.isFinite(n) || n <= 0) return '$0.00';
  if (n < 0.01) return '<$0.01';
  return `$${n.toFixed(n < 100 ? 2 : 0)}`;
}

const arr = <T,>(v: unknown): T[] => (Array.isArray(v) ? (v as T[]) : []);

/* Normalize the raw `dashboard.all` payload into the shapes the panels render.
 * Exported so the contract (server shape -> panel shape) is unit-tested against
 * a captured live payload — the panels themselves stay dumb over clean data. */
export function toDashData(raw: RawDashboard | null | undefined): DashData {
  const r = raw ?? {};
  // A supplied legacy tier array (including empty) takes precedence. Native
  // kind totals have no tier attribution; retain that absence explicitly.
  const memRaw = r.memory_stats;
  const memory: MemoryStat[] = Array.isArray(memRaw) ? memRaw
    : Array.isArray(memRaw?.tier_kinds) ? memRaw.tier_kinds
    : arr<{ kind: string; count: number }>(memRaw?.kinds).map(row => ({
      kind: row.kind, count: row.count, tier: null,
    }));
  const memoryError = !Array.isArray(memRaw) && typeof memRaw?.error === 'string' && memRaw.error.trim()
    ? memRaw.error.trim()
    : null;
  const alerts = [...arr<DashboardAlert>(r.alerts)];
  if (memoryError && !alerts.some(a => a.id === 'memory_offline')) {
    alerts.push({
      id: 'memory_offline',
      severity: 'warning',
      component: 'memory',
      title: 'Memory module offline',
      message: 'Running without memory recall or injection. Chatlogs are still saved to PostgreSQL.',
      detail: memoryError,
    });
  }
  // Only a real onboard report (with a `steps` array) is renderable; the
  // server's `{error: …}` stub falls back to null.
  const onboard = r.onboard;
  return {
    delegations: arr<Delegation>(r.delegations),
    metrics: arr<Metric>(r.metrics),
    traces: arr<Trace>(r.traces),
    memory,
    memoryError,
    alerts,
    codeIndex: !Array.isArray(memRaw) ? memRaw?.code_index ?? null : null,
    graphFusion: !Array.isArray(memRaw) ? memRaw?.graph_fusion_enabled ?? null : null,
    plans: arr<Plan>(r.plans),
    logs: arr<LogEntry>(r.logs),
    lsp: r.lsp ?? null,
    agents: arr<Agent>(r.agents),
    onboard: Array.isArray((onboard as OnboardReport | undefined)?.steps)
      ? (onboard as OnboardReport)
      : null,
    tokenAudit: arr<TokenAudit>(r.token_audit),
    decisions: arr<Decision>(r.decisions),
    sessions: arr<Session>(r.sessions),
    audit: arr<AuditRow>(r.audit),
    auditSummary: r.audit_summary || {
      total: 0, allow: 0, block: 0, rewrite: 0, approval_required: 0, other: 0,
    },
  };
}

