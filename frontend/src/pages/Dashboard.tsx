import { useEffect, useRef, useState, useCallback } from 'react';
import { Button } from '@rakuensoftware/smoothgui';
import {
  AlertsBanner,
  CachePanel,
  CodeIndexPanel,
  ConfidenceByRolePanel,
  CostByAgentPanel,
  CostPanel,
  DelegationsPanel,
  FailuresPanel,
  fmtCompact,
  fmtDuration,
  fmtUsd,
  GuardrailPanel,
  LatencyByRolePanel,
  LspPanel,
  MemoryPanel,
  MetricsPanel,
  ModelsPanel,
  OnboardPanel,
  PlansPanel,
  ProviderMixPanel,
  SessionsPanel,
  SuccessByAgentPanel,
  toDashData,
  TopToolsPanel,
  TracesPanel,
  type DashData,
  type DashboardAlert,
  type RawDashboard,
} from './dashboard/DashboardPanels';

export { AlertsBanner, MemoryPanel, toDashData, fmtDuration, fmtCompact, fmtUsd };
export type { DashboardAlert };

interface PanelDef {
  id: string;
  title: string;
  defaultOn: boolean;
  render: (d: DashData) => React.ReactNode;
}

const PANELS: PanelDef[] = [
  { id: 'readiness',   title: 'Readiness',        defaultOn: true,  render: d => <OnboardPanel data={d.onboard} /> },
  { id: 'models',      title: 'Models',           defaultOn: true,  render: d => <ModelsPanel data={d.agents} /> },
  { id: 'sessions',    title: 'Active Sessions',  defaultOn: true,  render: d => <SessionsPanel data={d.sessions} /> },
  { id: 'delegations', title: 'Delegations',      defaultOn: true,  render: d => <DelegationsPanel data={d.delegations} /> },
  { id: 'metrics',     title: 'Metrics',          defaultOn: true,  render: d => <MetricsPanel data={d.metrics} /> },
  { id: 'cost',        title: 'Cost / Tokens',    defaultOn: true,  render: d => <CostPanel data={d.tokenAudit} /> },
  { id: 'guardrail',   title: 'Guardrail Actions',defaultOn: true,  render: d => <GuardrailPanel data={d.auditSummary} /> },
  { id: 'plans',       title: 'Execution Plans',  defaultOn: true,  render: d => <PlansPanel data={d.plans} /> },
  { id: 'traces',      title: 'Traces',           defaultOn: true,  render: d => <TracesPanel data={d.traces} /> },
  // Available to add:
  { id: 'success',     title: 'Success by Agent', defaultOn: false, render: d => <SuccessByAgentPanel data={d.delegations} /> },
  { id: 'latency',     title: 'Latency by Role',  defaultOn: false, render: d => <LatencyByRolePanel data={d.delegations} /> },
  { id: 'toptools',    title: 'Top Tools',        defaultOn: false, render: d => <TopToolsPanel data={d.traces} /> },
  { id: 'tokagent',    title: 'Tokens by Agent',  defaultOn: false, render: d => <CostByAgentPanel data={d.tokenAudit} /> },
  { id: 'cache',       title: 'Cache Efficiency', defaultOn: false, render: d => <CachePanel data={d.tokenAudit} /> },
  { id: 'failures',    title: 'Failures',         defaultOn: false, render: d => <FailuresPanel data={d.delegations} /> },
  { id: 'provider',    title: 'Provider Mix',     defaultOn: false, render: d => <ProviderMixPanel data={d.agents} /> },
  { id: 'confidence',  title: 'Confidence',       defaultOn: false, render: d => <ConfidenceByRolePanel data={d.delegations} /> },
  { id: 'code-index', title: 'Code index', defaultOn: true, render: d => <CodeIndexPanel data={d} /> },
  { id: 'memory',      title: 'Memory',           defaultOn: false, render: d => <MemoryPanel data={d.memory} error={d.memoryError} /> },
  { id: 'lsp',         title: 'LSP Health',       defaultOn: false, render: d => <LspPanel data={d.lsp ?? { errors: 0, warnings: 0, active_servers: 0 }} /> },
];

const LAYOUT_KEY = 'aimee_dash_layout_v1';

function defaultLayout(): string[] {
  return PANELS.filter(p => p.defaultOn).map(p => p.id);
}

/* Panel ids that have been renamed. A saved layout is filtered against PANELS,
 * so without this map an id from before a rename is simply dropped and the user
 * silently loses that panel from a layout they chose. */
const RENAMED_PANEL_IDS: Record<string, string> = { agents: 'models' };

export function loadLayout(): string[] {
  try {
    const raw = localStorage.getItem(LAYOUT_KEY);
    if (!raw) return defaultLayout();
    const ids = (JSON.parse(raw) as string[]).map(id => RENAMED_PANEL_IDS[id] ?? id);
    const valid = ids.filter(id => PANELS.some(p => p.id === id));
    return valid.length ? valid : defaultLayout();
  } catch {
    return defaultLayout();
  }
}

/* Customize popover: toggle panels on/off and reorder the enabled ones. */
function CustomizePopover({ layout, setLayout, onClose }: {
  layout: string[]; setLayout: (l: string[]) => void; onClose: () => void;
}) {
  const enabled = new Set(layout);
  const toggle = (id: string) => {
    setLayout(enabled.has(id) ? layout.filter(x => x !== id) : [...layout, id]);
  };
  const move = (id: string, dir: -1 | 1) => {
    const i = layout.indexOf(id);
    const j = i + dir;
    if (i < 0 || j < 0 || j >= layout.length) return;
    const next = [...layout];
    [next[i], next[j]] = [next[j], next[i]];
    setLayout(next);
  };
  // Enabled first (in order), then the rest.
  const ordered = [...layout, ...PANELS.map(p => p.id).filter(id => !enabled.has(id))];
  return (
    <>
      <div onClick={onClose} style={{ position: 'fixed', inset: 0, zIndex: 20 }} />
      <div style={{
        position: 'absolute', top: 40, right: 12, zIndex: 21, width: 280, maxHeight: '70vh', overflow: 'auto',
        background: 'var(--sg-surface)', border: '1px solid var(--sg-border-medium)', borderRadius: 8, boxShadow: '0 8px 24px rgba(0,0,0,0.15)', padding: 8,
      }}>
        <div style={{ fontSize: 12, fontWeight: 600, color: 'var(--sg-text-muted)', padding: '4px 6px 8px' }}>Customize panels</div>
        {ordered.map(id => {
          const p = PANELS.find(x => x.id === id)!;
          const on = enabled.has(id);
          return (
            <div key={id} style={{ display: 'flex', alignItems: 'center', gap: 6, padding: '3px 6px', borderRadius: 4 }}
              title="Show or hide this panel on the dashboard.">
              <input type="checkbox" checked={on} onChange={() => toggle(id)} />
              <span style={{ flex: 1, fontSize: 13, color: on ? 'var(--sg-text)' : 'var(--sg-text-hint)' }}>{p.title}</span>
              {on && (
                <>
                  <Button size="sm" onClick={() => move(id, -1)} title="Move up" style={{ padding: '0 6px' }}>↑</Button>
                  <Button size="sm" onClick={() => move(id, 1)} title="Move down" style={{ padding: '0 6px' }}>↓</Button>
                </>
              )}
            </div>
          );
        })}
        <div style={{ display: 'flex', justifyContent: 'space-between', padding: '8px 6px 2px' }}>
          <Button size="sm" onClick={() => setLayout(defaultLayout())} title="Restore the default set and order of panels.">Reset</Button>
          <Button size="sm" onClick={onClose}>Done</Button>
        </div>
      </div>
    </>
  );
}

export default function Dashboard() {
  const [data, setData] = useState<DashData | null>(null);
  const [loading, setLoading] = useState(true);
  const [layout, setLayoutState] = useState<string[]>(loadLayout);
  const [customizing, setCustomizing] = useState(false);

  const setLayout = useCallback((l: string[]) => {
    setLayoutState(l);
    try { localStorage.setItem(LAYOUT_KEY, JSON.stringify(l)); } catch { /* ignore */ }
  }, []);

  const loadAbortRef = useRef<AbortController | null>(null);

  const load = useCallback(async () => {
    loadAbortRef.current?.abort();
    const controller = new AbortController();
    loadAbortRef.current = controller;
    try {
      const resp = await fetch('/api/dashboard', { signal: controller.signal });
      if (!resp.ok) throw new Error(`HTTP ${resp.status}`);
      const all = await resp.json() as RawDashboard;
      if (!controller.signal.aborted) setData(toDashData(all));
    } catch (err) {
      if (!controller.signal.aborted) console.error('Dashboard load failed', err);
    } finally {
      if (!controller.signal.aborted) setLoading(false);
    }
  }, []);

  useEffect(() => {
    if (document.visibilityState !== 'hidden') void load();
    const onVisible = () => { if (document.visibilityState === 'visible') void load(); };
    document.addEventListener('visibilitychange', onVisible);
    return () => {
      document.removeEventListener('visibilitychange', onVisible);
      loadAbortRef.current?.abort();
    };
  }, [load]);

  const shown = layout.map(id => PANELS.find(p => p.id === id)).filter(Boolean) as PanelDef[];

  return (
    // Fill the routed <main> EXACTLY (no negative-margin hack) so nothing overflows.
    <div style={{
      position: 'relative', height: '100%', width: '100%', boxSizing: 'border-box',
      display: 'flex', flexDirection: 'column', overflow: 'hidden', background: 'var(--sg-surface-active)',
    }}>
      <div style={{
        padding: '8px 16px', background: 'var(--sg-surface-alt)', borderBottom: '1px solid var(--sg-border)',
        display: 'flex', alignItems: 'center', gap: 12, flexShrink: 0,
      }}>
        <span style={{ fontSize: 14, fontWeight: 600, color: 'var(--sg-text-muted)' }}>Dashboard</span>
        <Button size="sm" onClick={load} title="Reload all dashboard data from the server.">Refresh</Button>
        <Button size="sm" onClick={() => setCustomizing(v => !v)} style={{ marginLeft: 'auto' }} title="Choose which panels are shown and reorder them.">⚙ Customize</Button>
        {loading && <span style={{ fontSize: 12, color: 'var(--sg-text-pale)' }}>Loading…</span>}
      </div>

      {customizing && <CustomizePopover layout={layout} setLayout={setLayout} onClose={() => setCustomizing(false)} />}

      {data && <AlertsBanner alerts={data.alerts} />}

      {/* Grid: 3 columns that never overflow horizontally (minmax(0,1fr)); rows are
          at least 200px and grow to fill. Few panels fill the viewport with no
          scroll; many panels scroll vertically only. */}
      {data && (
        shown.length === 0 ? (
          <div style={{ padding: 24, color: 'var(--sg-text-faint)', fontSize: 13 }}>
            No panels selected — click <b>⚙ Customize</b> to add some.
          </div>
        ) : (
          <div style={{
            flex: 1, minHeight: 0, boxSizing: 'border-box',
            display: 'grid', gridTemplateColumns: 'repeat(3, minmax(0, 1fr))',
            gridAutoRows: 'minmax(200px, 1fr)', gap: 8, padding: 8,
            overflowY: 'auto', overflowX: 'hidden',
          }}>
            {shown.map(p => <div key={p.id} style={{ minWidth: 0, minHeight: 0, overflow: 'hidden' }}>{p.render(data)}</div>)}
          </div>
        )
      )}
    </div>
  );
}
