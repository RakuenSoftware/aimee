import { memo, useEffect, useRef, useState, useCallback } from 'react';
import { Button, Drawer, tokens } from '@rakuensoftware/smoothgui';
import { apiFetch } from '../../api/client';
import type { MetricRow, PluginInfo, WorkflowSessionInfo } from './chatTypes';

export * from './chatTypes';
export { ChannelSidebar, ChannelView } from './ChatChannels';

interface CollabRule {
  id: number;
  text: string;
  reason: string;
  proposed_by: string;
  status: string;
  created_at: string;
  decided_at: string;
}

export const RulesPanel = memo(function RulesPanel({ open, onToggle }: { open: boolean; onToggle: () => void }) {
  const [rules, setRules] = useState<CollabRule[]>([]);
  const [epoch, setEpoch] = useState(0);
  const mountedRef = useRef(true);

  const abortRef = useRef<AbortController | null>(null);

  useEffect(() => {
    mountedRef.current = true;
    return () => {
      mountedRef.current = false;
      abortRef.current?.abort();
    };
  }, []);

  const fetchRules = useCallback(() => {
    abortRef.current?.abort();
    const controller = new AbortController();
    abortRef.current = controller;
    fetch('/api/rules', { signal: controller.signal })
      .then(r => r.json())
      .then((data: CollabRule[]) => {
        if (!controller.signal.aborted && mountedRef.current && Array.isArray(data)) setRules(data);
      })
      .catch(() => {});
    fetch('/api/rules/active', { signal: controller.signal })
      .then(r => r.json())
      .then((data: { epoch?: number }) => {
        if (!controller.signal.aborted && mountedRef.current && typeof data.epoch === 'number') setEpoch(data.epoch);
      })
      .catch(() => {});
  }, []);

  useEffect(() => {
    if (open) fetchRules();
  }, [open, fetchRules]);

  async function doAction(id: number, action: string) {
    try {
      const r = await apiFetch(`/api/rules/${id}/${action}`, { method: 'POST' });
      if (r.ok) fetchRules();
    } catch { /* ignore transient rule mutation error */ }
  }

  const proposed = rules.filter(r => r.status === 'proposed');
  const active = rules.filter(r => r.status === 'active');
  const inactive = rules.filter(r => r.status === 'rejected' || r.status === 'retired');

  return (
    <Drawer
      open={open}
      onToggle={onToggle}
      title="Rules"
      subtitle={`epoch ${epoch}`}
      badge={active.length || undefined}
      alert={proposed.length > 0 ? <span style={{ color: tokens.warning, fontWeight: 'bold' }}>{proposed.length} pending</span> : undefined}
      side="right"
      width={280}
    >
        {proposed.length > 0 && (
          <div style={{ marginBottom: 12 }}>
            <div style={{ color: tokens.warning, fontWeight: 'bold', fontSize: '11px', marginBottom: 4, textTransform: 'uppercase' }}>
              Pending Approval
            </div>
            {proposed.map(r => (
              <div key={r.id} style={{
                padding: '8px', marginBottom: 6, background: tokens.surface,
                border: `1px solid ${tokens.borderMedium}`, borderRadius: '4px',
              }}>
                <div style={{ color: tokens.text, marginBottom: 4 }}>{r.text}</div>
                {r.reason && (
                  <div style={{ color: tokens.textFaint, fontSize: '11px', marginBottom: 6 }}>
                    {r.reason}
                  </div>
                )}
                <div style={{ color: tokens.textHint, fontSize: '10px', marginBottom: 6 }}>
                  by {r.proposed_by || 'unknown'}
                </div>
                <div style={{ display: 'flex', gap: 6 }}>
                  <Button
                    variant="primary"
                    size="sm"
                    onClick={() => doAction(r.id, 'approve')}
                  >
                    Approve
                  </Button>
                  <Button
                    variant="danger"
                    size="sm"
                    onClick={() => doAction(r.id, 'reject')}
                  >
                    Reject
                  </Button>
                </div>
              </div>
            ))}
          </div>
        )}
        {active.length > 0 && (
          <div style={{ marginBottom: 12 }}>
            <div style={{ color: tokens.primary, fontWeight: 'bold', fontSize: '11px', marginBottom: 4, textTransform: 'uppercase' }}>
              Active ({active.length}/{COLLAB_MAX_ACTIVE})
            </div>
            {active.map(r => (
              <div key={r.id} style={{
                padding: '8px', marginBottom: 6, background: tokens.surface,
                border: `1px solid ${tokens.borderMedium}`, borderRadius: '4px',
              }}>
                <div style={{ color: tokens.text, marginBottom: 4 }}>{r.text}</div>
                <div style={{ display: 'flex', justifyContent: 'flex-end' }}>
                  <Button
                    variant="default"
                    size="sm"
                    onClick={() => doAction(r.id, 'retire')}
                  >
                    Retire
                  </Button>
                </div>
              </div>
            ))}
          </div>
        )}
        {inactive.length > 0 && (
          <details style={{ marginBottom: 12 }}>
            <summary style={{ color: tokens.textFaint, fontSize: '11px', cursor: 'pointer', textTransform: 'uppercase' }}>
              History ({inactive.length})
            </summary>
            <div style={{ marginTop: 4 }}>
              {inactive.map(r => (
                <div key={r.id} style={{
                  padding: '6px', marginBottom: 4, fontSize: '12px',
                  color: tokens.textFaint, borderLeft: `2px solid ${tokens.borderLight}`, paddingLeft: 8,
                }}>
                  <span style={{ textDecoration: 'line-through' }}>{r.text}</span>
                  <span style={{ marginLeft: 6, fontSize: '10px', color: tokens.textHint }}>
                    ({r.status})
                  </span>
                </div>
              ))}
            </div>
          </details>
        )}
        {rules.length === 0 && (
          <div style={{ color: tokens.textFaint, textAlign: 'center', padding: '20px 0' }}>
            No collaborative rules yet. Agents can propose rules via the rules_propose tool.
          </div>
        )}
    </Drawer>
  );
});

const COLLAB_MAX_ACTIVE = 10;

export const ContextPanel = memo(function ContextPanel({ open, onToggle, sessionUsage, sessionId, msgCount, metrics }: {
  open: boolean;
  onToggle: () => void;
  sessionUsage: { in: number; out: number; cost: number; kind: string };
  sessionId: string;
  msgCount: number;
  metrics: MetricRow[];
}) {
  // metrics rows are realized spend (the server reader filters out
  // estimated/avoided/partial), so this total is realized billable spend.
  const totalCost = metrics.reduce((s, m) => s + m.estimated_cost_usd, 0);
  const totalTokens = metrics.reduce((s, m) => s + m.tokens + m.cache_write_tokens + m.cache_read_tokens, 0);
  const sessionTokens = sessionUsage.in + sessionUsage.out;
  const usagePct = totalCost > 0 ? (sessionUsage.cost / totalCost * 100) : 0;

  return (
    <Drawer
      open={open}
      onToggle={onToggle}
      title="Context"
      side="right"
      width={260}
    >
        <div style={{ marginBottom: 12 }}>
          <div style={{ color: tokens.textSecondary, fontSize: '11px', fontWeight: 700, textTransform: 'uppercase', marginBottom: 6 }}>Session</div>
          <div style={{ display: 'flex', justifyContent: 'space-between', marginBottom: 3 }}>
            <span style={{ color: tokens.textFaint, fontSize: '12px' }}>ID</span>
            <span style={{ color: tokens.textPale, fontSize: '12px', fontFamily: 'monospace' }}>
              {sessionId ? sessionId.slice(0, 8) + '…' : '—'}
            </span>
          </div>
          <div style={{ display: 'flex', justifyContent: 'space-between', marginBottom: 3 }}>
            <span style={{ color: tokens.textFaint, fontSize: '12px' }}>Messages</span>
            <span style={{ color: tokens.textPale, fontSize: '12px' }}>{msgCount}</span>
          </div>
        </div>

        <div style={{ marginBottom: 12 }}>
          <div style={{ color: tokens.textSecondary, fontSize: '11px', fontWeight: 700, textTransform: 'uppercase', marginBottom: 6 }}>Tokens Used</div>
          <div style={{ display: 'flex', justifyContent: 'space-between', marginBottom: 3 }}>
            <span style={{ color: tokens.textFaint, fontSize: '12px' }}>Input</span>
            <span style={{ color: tokens.textPale, fontSize: '12px' }}>{sessionUsage.in.toLocaleString()}</span>
          </div>
          <div style={{ display: 'flex', justifyContent: 'space-between', marginBottom: 3 }}>
            <span style={{ color: tokens.textFaint, fontSize: '12px' }}>Output</span>
            <span style={{ color: tokens.textPale, fontSize: '12px' }}>{sessionUsage.out.toLocaleString()}</span>
          </div>
          <div style={{ display: 'flex', justifyContent: 'space-between', marginBottom: 3 }}>
            <span style={{ color: tokens.textFaint, fontSize: '12px' }}>Total</span>
            <span style={{ color: tokens.text, fontSize: '12px', fontWeight: 600 }}>{sessionTokens.toLocaleString()}</span>
          </div>
        </div>

        <div style={{ marginBottom: 12 }}>
          <div style={{ color: tokens.textSecondary, fontSize: '11px', fontWeight: 700, textTransform: 'uppercase', marginBottom: 6 }}>Spend (realized)</div>
          <div style={{ display: 'flex', justifyContent: 'space-between', marginBottom: 3 }}>
            <span style={{ color: tokens.textFaint, fontSize: '12px' }}>
              Session{sessionUsage.kind && sessionUsage.kind !== 'realized' ? ` (${sessionUsage.kind})` : ''}
            </span>
            <span style={{ color: sessionUsage.cost > 0 ? tokens.text : tokens.textPale, fontSize: '12px' }}>
              {sessionUsage.cost > 0 ? `~$${sessionUsage.cost.toFixed(4)}` : '—'}
            </span>
          </div>
          {totalCost > 0 && (
            <>
              <div style={{ display: 'flex', justifyContent: 'space-between', marginBottom: 3 }}>
                <span style={{ color: tokens.textFaint, fontSize: '12px' }}>All-time realized</span>
                <span style={{ color: tokens.textPale, fontSize: '12px' }}>${totalCost.toFixed(4)}</span>
              </div>
              <div style={{ display: 'flex', justifyContent: 'space-between', marginBottom: 3 }}>
                <span style={{ color: tokens.textFaint, fontSize: '12px' }}>Usage %</span>
                <span style={{ color: tokens.textPale, fontSize: '12px' }}>
                  {usagePct > 0 ? `${usagePct.toFixed(1)}%` : '—'}
                </span>
              </div>
            </>
          )}
        </div>

        {totalTokens > 0 && metrics.length > 0 && (
          <div>
            <div style={{ color: tokens.textSecondary, fontSize: '11px', fontWeight: 700, textTransform: 'uppercase', marginBottom: 6 }}>Provider Breakdown</div>
            {metrics.map(m => {
              const mTokens = m.tokens + m.cache_write_tokens + m.cache_read_tokens;
              const pct = totalCost > 0 ? m.estimated_cost_usd / totalCost * 100 : 0;
              return (
                <div key={m.role} style={{
                  padding: '6px 8px', marginBottom: 4, background: tokens.surface,
                  border: `1px solid ${tokens.borderLight}`, borderRadius: '4px',
                }}>
                  <div style={{ display: 'flex', justifyContent: 'space-between', marginBottom: 2 }}>
                    <span style={{ color: tokens.text, fontSize: '12px', fontWeight: 600 }}>{m.role}</span>
                    <span style={{ color: tokens.textSecondary, fontSize: '11px' }}>
                      {pct > 0.05 ? `${pct.toFixed(0)}%` : '<1%'}
                    </span>
                  </div>
                  <div style={{ display: 'flex', justifyContent: 'space-between' }}>
                    <span style={{ color: tokens.textFaint, fontSize: '11px' }}>{mTokens.toLocaleString()} tok</span>
                    <span style={{ color: tokens.textFaint, fontSize: '11px' }}>${m.estimated_cost_usd.toFixed(4)}</span>
                  </div>
                </div>
              );
            })}
          </div>
        )}
    </Drawer>
  );
});

export const PluginsPanel = memo(function PluginsPanel({ open, plugins, loading, error, onToggle, onRefresh, onPluginToggle }: {
  open: boolean;
  plugins: PluginInfo[];
  loading: boolean;
  error: string | null;
  onToggle: () => void;
  onRefresh: () => void;
  onPluginToggle: (name: string) => void;
}) {
  return (
    <Drawer
      open={open}
      onToggle={onToggle}
      title="Plugins"
      badge={plugins.length || undefined}
      side="right"
      width={300}
    >
        <div style={{ display: 'flex', justifyContent: 'flex-end', marginBottom: 8 }}>
          <Button variant="ghost" size="sm" onClick={onRefresh}>Refresh</Button>
        </div>
        {loading && <div style={{ color: tokens.textFaint }}>Loading plugins…</div>}
        {!loading && error && <div style={{ color: tokens.danger }}>{error}</div>}
        {!loading && !error && plugins.length === 0 && (
          <div style={{ color: tokens.textFaint, lineHeight: 1.5 }}>
            No plugins installed. Use <code>aimee plugin install &lt;path&gt;</code> to add one.
          </div>
        )}
        {!loading && !error && plugins.map(plugin => (
          <div key={plugin.name} style={{
            padding: '10px', marginBottom: 8, background: tokens.surface,
            border: `1px solid ${tokens.borderMedium}`, borderRadius: '6px',
          }}>
            <div style={{ display: 'flex', justifyContent: 'space-between', gap: 8, alignItems: 'center', marginBottom: 6 }}>
              <div style={{ minWidth: 0 }}>
                <div style={{ color: tokens.text, fontWeight: 600, overflow: 'hidden', textOverflow: 'ellipsis' }}>{plugin.name}</div>
                <div style={{ color: tokens.textHint, fontSize: '11px' }}>{plugin.version || 'unversioned'} · {plugin.kind || 'local'}</div>
              </div>
              <button
                onClick={() => onPluginToggle(plugin.name)}
                style={{
                  padding: '4px 10px', fontSize: '11px', borderRadius: '999px',
                  cursor: 'pointer', border: `1px solid ${plugin.enabled ? 'var(--sg-success-dark)' : tokens.borderMedium}`,
                  background: plugin.enabled ? 'var(--sg-success-bg)' : 'transparent',
                  color: plugin.enabled ? 'var(--sg-success)' : tokens.textSecondary,
                  whiteSpace: 'nowrap',
                }}
              >
                {plugin.enabled ? 'Enabled' : 'Disabled'}
              </button>
            </div>
            <div style={{ display: 'flex', gap: 12, color: tokens.textSecondary, fontSize: '11px', marginBottom: 6 }}>
              <span>{plugin.hook_count} hook{plugin.hook_count === 1 ? '' : 's'}</span>
              <span>{plugin.tool_count} tool{plugin.tool_count === 1 ? '' : 's'}</span>
            </div>
            <div style={{ color: tokens.textHint, fontSize: '10px', overflow: 'hidden', textOverflow: 'ellipsis', whiteSpace: 'nowrap' }} title={plugin.source_path}>
              {plugin.source_path}
            </div>
          </div>
        ))}
    </Drawer>
  );
});


export const WorkflowStatusCard = memo(function WorkflowStatusCard({
  channel,
  session,
  loading,
  error,
  changed,
  onChannelChange,
  onRefresh,
  onPause,
}: {
  channel: string;
  session: WorkflowSessionInfo | null;
  loading: boolean;
  error: string | null;
  changed: boolean;
  onChannelChange: (value: string) => void;
  onRefresh: () => void;
  onPause: () => void;
}) {
  return (
    <div style={{
      margin: '8px 16px 0',
      padding: '10px 12px',
      background: tokens.surfaceAlt,
      border: `1px solid ${tokens.borderLight}`,
      borderRadius: '8px',
      flexShrink: 0,
    }}>
      <div style={{ display: 'flex', alignItems: 'center', gap: '8px', marginBottom: '8px', flexWrap: 'wrap' }}>
        <span style={{ fontSize: '12px', fontWeight: 600, color: tokens.text }}>Workflow</span>
        {changed && (
          <span style={{
            padding: '2px 8px',
            borderRadius: '999px',
            fontSize: '10px',
            background: 'var(--sg-success-bg)',
            color: 'var(--sg-success)',
            border: '1px solid var(--sg-success-dark)',
          }}>
            Updated
          </span>
        )}
        <input
          value={channel}
          onChange={e => onChannelChange(e.target.value)}
          placeholder="Channel"
          style={{
            minWidth: '180px',
            flex: '0 1 240px',
            padding: '5px 8px',
            fontSize: '12px',
            background: tokens.surface,
            color: tokens.text,
            border: `1px solid ${tokens.borderMedium}`,
            borderRadius: '6px',
            outline: 'none',
          }}
        />
        <Button
          variant="default"
          size="sm"
          onClick={onRefresh}
        >
          Refresh
        </Button>
        {session && session.status !== 'complete' && (
          <Button
            variant="default"
            size="sm"
            onClick={onPause}
            style={{ color: tokens.warning }}
          >
            Pause
          </Button>
        )}
      </div>

      {loading && (
        <div style={{ fontSize: '12px', color: tokens.textHint }}>Loading workflow state…</div>
      )}
      {!loading && error && (
        <div style={{ fontSize: '12px', color: tokens.danger }}>{error}</div>
      )}
      {!loading && !error && !session && (
        <div style={{ fontSize: '12px', color: tokens.textFaint }}>
          No workflow session is currently bound to this channel.
        </div>
      )}
      {!loading && !error && session && (
        <div style={{ display: 'flex', flexDirection: 'column', gap: '6px' }}>
          <div style={{ display: 'flex', gap: '8px', flexWrap: 'wrap', alignItems: 'center' }}>
            <span style={{ fontSize: '12px', color: tokens.text }}>
              <strong>{session.template}</strong> in <code>{session.channel}</code>
            </span>
            <span style={{
              padding: '2px 8px',
              borderRadius: '999px',
              fontSize: '10px',
              background: session.status === 'active' ? 'var(--sg-success-bg)' : session.status === 'paused' ? 'var(--sg-warning-bg)' : 'var(--sg-info-bg)',
              color: session.status === 'active' ? 'var(--sg-success)' : session.status === 'paused' ? 'var(--sg-warning)' : 'var(--sg-info-border)',
              border: `1px solid ${tokens.borderMedium}`,
              textTransform: 'uppercase',
            }}>
              {session.status}
            </span>
            <span style={{ fontSize: '11px', color: tokens.textSecondary }}>
              Phase {session.current_phase + 1}/{session.phase_count}: {session.phase_name}
            </span>
            <span style={{ fontSize: '11px', color: tokens.textSecondary }}>
              Turn {session.current_turn + 1}/{session.turns_in_phase}
            </span>
          </div>
          <div style={{ fontSize: '12px', color: tokens.textSecondary }}>
            Expected next: <strong>{session.expected_agent || 'none'}</strong>
            {session.expected_role ? ` (${session.expected_role})` : ''}
          </div>
          {session.paused_reason && (
            <div style={{ fontSize: '12px', color: tokens.warning }}>
              Pause reason: {session.paused_reason}
            </div>
          )}
          {session.next_prompt && (
            <details>
              <summary style={{ cursor: 'pointer', fontSize: '11px', color: tokens.textHint }}>
                Next prompt
              </summary>
              <pre style={{
                margin: '6px 0 0',
                padding: '8px',
                background: tokens.surface,
                border: `1px solid ${tokens.borderLight}`,
                borderRadius: '6px',
                fontSize: '11px',
                color: tokens.textPale,
                whiteSpace: 'pre-wrap',
                maxHeight: '140px',
                overflowY: 'auto',
              }}>
                {session.next_prompt}
              </pre>
            </details>
          )}
        </div>
      )}
    </div>
  );
});

