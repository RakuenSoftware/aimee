import { useEffect, useRef, useState, useCallback } from 'react';
import { Button, Drawer, tokens } from '@rakuensoftware/smoothgui';
import type { ChannelMessage } from './channelMessages';
import { renderWithMentions } from './markdown';
import type { Message } from '../../ir/session';

/* ---- Types ---- */

export interface BootstrapStack {
  name: string;
}

export interface PersonaInfo {
  name: string;
  description?: string;
}


export interface WorkflowSessionInfo {
  id: number;
  template: string;
  channel: string;
  status: string;
  current_phase: number;
  current_turn: number;
  phase_count: number;
  turns_in_phase: number;
  phase_name: string;
  expected_agent: string;
  expected_role: string;
  paused_reason: string;
  created_at: string;
  updated_at: string;
  next_prompt?: string;
  recent_context?: string;
}

export interface ChannelInfo {
  name: string;
  created_at?: string;
}

export interface PluginInfo {
  name: string;
  version: string;
  kind: string;
  enabled: boolean;
  hook_count: number;
  tool_count: number;
  source_path: string;
}

export interface MetricRow {
  role: string;
  total: number;
  tokens: number;
  cache_write_tokens: number;
  cache_read_tokens: number;
  estimated_cost_usd: number;
}

export interface ModelInfo {
  name: string;
  family: string;
  slot: number;
  state: string;
  role: string;
  registered_at: number;
  last_heartbeat: number;
}

interface MentionQuery {
  start: number;
  end: number;
  query: string;
}

/* ---- Persistence ---- */

const CHANNEL_KEY = 'aimee_active_channel';
const RULES_BANNER_DISMISSED_KEY = 'aimee_rules_banner_dismissed';
// How many of a tab's most-recent messages the transcript renders by default.
// Full canonical history remains in its durable projection; only this window is mounted
// to the DOM, so render cost is bounded by the
// window, not the whole conversation. Scrolling/"show earlier" reveals the rest.
export const TRANSCRIPT_WINDOW = 150;
export const TRANSCRIPT_WINDOW_STEP = 150;

export function loadActiveChannel(): string | null {
  try { return localStorage.getItem(CHANNEL_KEY); } catch { return null; }
}

export function saveActiveChannel(name: string | null): void {
  try {
    if (name) localStorage.setItem(CHANNEL_KEY, name);
    else localStorage.removeItem(CHANNEL_KEY);
  } catch { /* ignore */ }
}

export function newAimeeSessionId(): string {
  try {
    const cryptoApi = globalThis.crypto;
    if (cryptoApi?.randomUUID) return `web-${cryptoApi.randomUUID()}`;
  } catch { /* ignore */ }
  return `web-${Date.now().toString(36)}-${Math.random().toString(36).slice(2, 10)}`;
}

// Send identity belongs to the queued action, independently of its text or SID.
export function newOriginalInputOperationUUID(): string {
  const api = globalThis.crypto;
  try { if (api?.randomUUID) return api.randomUUID(); } catch { /* try CSPRNG bytes */ }
  if (!api?.getRandomValues) throw new Error('Could not create a send identifier. Your message is retained.');
  const bytes = api.getRandomValues(new Uint8Array(16));
  bytes[6] = (bytes[6] & 0x0f) | 0x40;
  bytes[8] = (bytes[8] & 0x3f) | 0x80;
  const hex = Array.from(bytes, byte => byte.toString(16).padStart(2, '0')).join('');
  return `${hex.slice(0, 8)}-${hex.slice(8, 12)}-${hex.slice(12, 16)}-${hex.slice(16, 20)}-${hex.slice(20)}`;
}

function rulesBannerDismissedKey(root: string): string {
  return root ? `${RULES_BANNER_DISMISSED_KEY}:${root}` : RULES_BANNER_DISMISSED_KEY;
}

export function loadRulesBannerDismissed(root = ''): boolean {
  try { return localStorage.getItem(rulesBannerDismissedKey(root)) === '1'; } catch { return false; }
}

export function saveRulesBannerDismissed(dismissed: boolean, root = ''): void {
  try {
    const key = rulesBannerDismissedKey(root);
    if (dismissed) localStorage.setItem(key, '1');
    else localStorage.removeItem(key);
  } catch { /* ignore */ }
}

export function isAbortError(err: unknown): boolean {
  return err instanceof Error && err.name === 'AbortError';
}

/* ---- Markdown renderer ---- */

export interface BootstrapStatus {
  has_rules: boolean;
  stacks?: BootstrapStack[];
}

export interface QueuedChatSend {
  operationUUID?: string;
  sessionId: string;
  historyVersion: number;
  projectRoot: string;
  message: Message;
  version: number;
  /* aimeeSid of the tab this send was enqueued from. Captured at enqueue time so
   * the turn — and its busy indicator — stays bound to the originating tab even
   * if the user switches tabs before the queue drains. */
  originSid: string;
}

/* Per-session work state. The chat renders only the active tab's conversation, so
 * a single component-wide "working" flag lit up the indicator on whatever tab the
 * user viewed, not the one actually running a turn. Keying work by aimeeSid lets
 * the render derive busy/iteration state for the active tab alone. */
export interface SidWork {
  pending: number;  // in-flight send controllers for this sid
  queued: number;   // queued (not yet dispatched) sends for this sid
  iterCur: number;  // current agent iteration (0 = none)
  iterMax: number;
}

/* ---- Collaborative Rules Panel ---- */

interface CollabRule {
  id: number;
  text: string;
  reason: string;
  proposed_by: string;
  status: string;
  created_at: string;
  decided_at: string;
}

export function RulesPanel({ open, onToggle }: { open: boolean; onToggle: () => void }) {
  const [rules, setRules] = useState<CollabRule[]>([]);
  const [epoch, setEpoch] = useState(0);

  const fetchRules = useCallback(() => {
    fetch('/api/rules')
      .then(r => r.json())
      .then((data: CollabRule[]) => {
        if (Array.isArray(data)) setRules(data);
      })
      .catch(() => {});
    fetch('/api/rules/active')
      .then(r => r.json())
      .then((data: { epoch?: number }) => {
        if (typeof data.epoch === 'number') setEpoch(data.epoch);
      })
      .catch(() => {});
  }, []);

  useEffect(() => {
    if (open) fetchRules();
  }, [open, fetchRules]);

  async function doAction(id: number, action: string) {
    await fetch(`/api/rules/${id}/${action}`, {
      method: 'POST',
      headers: { 'X-CSRF-Token': window._csrf || '' },
    });
    fetchRules();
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
}

const COLLAB_MAX_ACTIVE = 10;

export function ContextPanel({ open, onToggle, sessionUsage, sessionId, msgCount, metrics }: {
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
}

export function PluginsPanel({ open, plugins, loading, error, onToggle, onRefresh, onPluginToggle }: {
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
}


export function WorkflowStatusCard({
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
}

/* ---- @mention highlight ---- */

/* ---- ChannelSidebar ---- */

interface ChannelSidebarProps {
  channels: ChannelInfo[];
  activeChannel: string | null;
  unreadCounts: Record<string, number>;
  onSelect: (name: string) => void;
  onDeselect: () => void;
  onCreateChannel: (name: string) => void;
}

export function ChannelSidebar({
  channels, activeChannel, unreadCounts, onSelect, onDeselect, onCreateChannel,
}: ChannelSidebarProps) {
  const [newName, setNewName] = useState('');

  function handleCreate(e: React.FormEvent) {
    e.preventDefault();
    const n = newName.trim();
    if (!n) return;
    onCreateChannel(n);
    setNewName('');
  }

  return (
    <div style={{
      width: '180px', flexShrink: 0,
      borderRight: `1px solid ${tokens.border}`,
      background: tokens.surfaceAlt,
      display: 'flex', flexDirection: 'column',
      overflow: 'hidden',
    }}>
      <div style={{
        padding: '10px 12px', borderBottom: `1px solid ${tokens.borderLight}`,
        fontSize: '11px', fontWeight: 700, color: tokens.textSecondary,
        textTransform: 'uppercase', letterSpacing: '0.06em',
        display: 'flex', justifyContent: 'space-between', alignItems: 'center',
      }}>
        <span>Channels</span>
        {activeChannel && (
          <button
            onClick={onDeselect}
            title="Back to chat"
            style={{
              background: 'none', border: 'none', cursor: 'pointer',
              color: tokens.textPale, fontSize: '14px', padding: '0 2px',
            }}
          >✕</button>
        )}
      </div>

      <div style={{ flex: 1, overflowY: 'auto' }}>
        {channels.length === 0 && (
          <div style={{ padding: '12px', fontSize: '12px', color: tokens.textPale }}>
            No channels yet
          </div>
        )}
        {channels.map(ch => {
          const unread = unreadCounts[ch.name] ?? 0;
          const isActive = activeChannel === ch.name;
          return (
            <button
              key={ch.name}
              onClick={() => onSelect(ch.name)}
              style={{
                width: '100%', textAlign: 'left',
                padding: '8px 12px',
                background: isActive ? tokens.primary + '22' : 'none',
                border: 'none', cursor: 'pointer',
                color: isActive ? tokens.primary : tokens.text,
                fontSize: '13px',
                display: 'flex', justifyContent: 'space-between', alignItems: 'center',
                borderLeft: isActive ? `3px solid ${tokens.primary}` : '3px solid transparent',
              }}
            >
              <span style={{ overflow: 'hidden', textOverflow: 'ellipsis', whiteSpace: 'nowrap' }}>
                # {ch.name}
              </span>
              {unread > 0 && (
                <span style={{
                  background: tokens.primary, color: 'var(--sg-surface)',
                  borderRadius: '10px', fontSize: '10px', fontWeight: 700,
                  padding: '1px 6px', minWidth: '18px', textAlign: 'center',
                }}>
                  {unread > 99 ? '99+' : unread}
                </span>
              )}
            </button>
          );
        })}
      </div>

      {/* Create channel form */}
      <form onSubmit={handleCreate} style={{
        padding: '8px 10px', borderTop: `1px solid ${tokens.borderLight}`,
        display: 'flex', gap: '4px',
      }}>
        <input
          value={newName}
          onChange={e => setNewName(e.target.value)}
          placeholder="new channel…"
          style={{
            flex: 1, fontSize: '12px', padding: '4px 6px',
            background: tokens.surface, color: tokens.text,
            border: `1px solid ${tokens.borderMedium}`, borderRadius: '4px',
            outline: 'none',
          }}
        />
        <button type="submit" style={{
          fontSize: '14px', background: 'none', border: 'none',
          cursor: 'pointer', color: tokens.primary, padding: '0 4px',
        }}>+</button>
      </form>
    </div>
  );
}

/* ---- ChannelView: per-channel message timeline ---- */

interface ChannelViewProps {
  channelName: string;
  messages: ChannelMessage[];
  agents: ModelInfo[];
  onSend: (text: string) => void;
}

function mentionStateColor(state: string): string {
  if (state === 'active') return 'var(--sg-success)';
  if (state === 'idle') return 'var(--sg-warning)';
  return tokens.textPale;
}

function findMentionQuery(text: string, cursor: number): MentionQuery | null {
  const safeCursor = Math.max(0, Math.min(cursor, text.length));
  let start = safeCursor - 1;
  while (start >= 0) {
    const ch = text[start];
    if (ch === '@') break;
    if (!/[A-Za-z0-9._-]/.test(ch)) return null;
    start--;
  }
  if (start < 0 || text[start] !== '@') return null;
  if (start > 0 && /[A-Za-z0-9._-]/.test(text[start - 1])) return null;
  const query = text.slice(start + 1, safeCursor);
  if (!/^[A-Za-z0-9._-]*$/.test(query)) return null;
  return { start, end: safeCursor, query };
}

function applyMention(text: string, mention: MentionQuery, name: string): { nextText: string; nextCursor: number } {
  const replacement = `@${name}`;
  const suffix = text.slice(mention.end);
  const needsSpace = suffix.length === 0 || /\s/.test(suffix[0]) ? '' : ' ';
  const nextText = `${text.slice(0, mention.start)}${replacement}${needsSpace}${suffix}`;
  const nextCursor = mention.start + replacement.length + needsSpace.length;
  return { nextText, nextCursor };
}


export function ChannelView({ channelName, messages, agents, onSend }: ChannelViewProps) {
  const [text, setText] = useState('');
  const [selectionStart, setSelectionStart] = useState(0);
  const [mentionIndex, setMentionIndex] = useState(0);
  const endRef = useRef<HTMLDivElement>(null);
  const textareaRef = useRef<HTMLTextAreaElement>(null);

  useEffect(() => {
    endRef.current?.scrollIntoView({ behavior: 'smooth' });
  }, [messages]);

  const mention = findMentionQuery(text, selectionStart);
  const mentionCandidates = mention
    ? agents
      .filter(agent => {
        if (agent.state === 'offline') return false;
        if (!mention.query) return true;
        return agent.name.toLowerCase().startsWith(mention.query.toLowerCase());
      })
      .sort((a, b) => {
        const stateRank = (value: string) => value === 'active' ? 0 : value === 'idle' ? 1 : 2;
        return stateRank(a.state) - stateRank(b.state) || a.name.localeCompare(b.name);
      })
      .slice(0, 6)
    : [];

  useEffect(() => {
    setMentionIndex(0);
  }, [mention?.query, mentionCandidates.length]);

  function selectMention(name: string) {
    if (!mention) return;
    const { nextText, nextCursor } = applyMention(text, mention, name);
    setText(nextText);
    setSelectionStart(nextCursor);
    requestAnimationFrame(() => {
      textareaRef.current?.focus();
      textareaRef.current?.setSelectionRange(nextCursor, nextCursor);
    });
  }

  function handleKeyDown(e: React.KeyboardEvent<HTMLTextAreaElement>) {
    if (mentionCandidates.length > 0) {
      if (e.key === 'ArrowDown') {
        e.preventDefault();
        setMentionIndex(prev => (prev + 1) % mentionCandidates.length);
        return;
      }
      if (e.key === 'ArrowUp') {
        e.preventDefault();
        setMentionIndex(prev => (prev - 1 + mentionCandidates.length) % mentionCandidates.length);
        return;
      }
      if (e.key === 'Tab') {
        e.preventDefault();
        selectMention(mentionCandidates[mentionIndex]?.name ?? mentionCandidates[0].name);
        return;
      }
      if (e.key === 'Escape') {
        e.preventDefault();
        setSelectionStart(text.length);
        return;
      }
      if (e.key === 'Enter' && !e.shiftKey) {
        e.preventDefault();
        selectMention(mentionCandidates[mentionIndex]?.name ?? mentionCandidates[0].name);
        return;
      }
    }
    if (e.key === 'Enter' && !e.shiftKey) {
      e.preventDefault();
      const t = text.trim();
      if (t) { onSend(t); setText(''); }
    }
  }

  return (
    <div style={{ flex: 1, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
      <div style={{
        padding: '8px 14px', background: tokens.surfaceAlt,
        borderBottom: `1px solid ${tokens.border}`,
        fontSize: '13px', fontWeight: 600, color: tokens.text,
      }}>
        # {channelName}
      </div>
      <div style={{ flex: 1, overflowY: 'auto', padding: '12px 16px', display: 'flex', flexDirection: 'column', gap: '8px' }}>
        {messages.length === 0 && (
          <div style={{ color: tokens.textPale, fontSize: '13px' }}>No messages yet.</div>
        )}
        {messages.map((m, i) => (
          <div key={m.id ?? i} style={{ fontSize: '13px' }}>
            <span style={{ fontWeight: 600, color: tokens.primary, marginRight: '6px' }}>
              {m.sender}
            </span>
            {m.created_at && (
              <span style={{ fontSize: '11px', color: tokens.textPale, marginRight: '8px' }}>
                {new Date(/(?:Z|[+-]\d\d:\d\d)$/.test(m.created_at) ? m.created_at : m.created_at + 'Z').toLocaleTimeString()}
              </span>
            )}
            <span
              dangerouslySetInnerHTML={{ __html: renderWithMentions(m.message.blocks.map(block => block.text ?? '').join('\n')) }}
            />
          </div>
        ))}
        <div ref={endRef} />
      </div>
      <div style={{
        padding: '10px 14px', background: tokens.surfaceAlt,
        borderTop: `1px solid ${tokens.border}`,
        display: 'flex', gap: '8px', position: 'relative',
      }}>
        {mentionCandidates.length > 0 && (
          <div style={{
            position: 'absolute',
            left: 14,
            right: 98,
            bottom: 62,
            background: tokens.surface,
            border: `1px solid ${tokens.borderMedium}`,
            borderRadius: '8px',
            boxShadow: '0 12px 28px rgba(0,0,0,0.18)',
            overflow: 'hidden',
            zIndex: 5,
          }}>
            {mentionCandidates.map((agent, index) => (
              <button
                key={agent.name}
                onMouseDown={e => {
                  e.preventDefault();
                  selectMention(agent.name);
                }}
                style={{
                  width: '100%',
                  padding: '8px 10px',
                  border: 'none',
                  borderTop: index === 0 ? 'none' : `1px solid ${tokens.borderLight}`,
                  background: index === mentionIndex ? `${tokens.primary}22` : tokens.surface,
                  color: tokens.text,
                  cursor: 'pointer',
                  display: 'flex',
                  alignItems: 'center',
                  justifyContent: 'space-between',
                  textAlign: 'left',
                  gap: '8px',
                }}
              >
                <span style={{ minWidth: 0 }}>
                  <span style={{ fontWeight: 600, marginRight: '8px' }}>@{agent.name}</span>
                  {agent.role && (
                    <span style={{ color: tokens.textHint, fontSize: '11px' }}>{agent.role}</span>
                  )}
                </span>
                <span style={{ color: mentionStateColor(agent.state), fontSize: '11px', textTransform: 'capitalize' }}>
                  {agent.state}
                </span>
              </button>
            ))}
          </div>
        )}
        <textarea
          ref={textareaRef}
          value={text}
          onChange={e => {
            setText(e.target.value);
            setSelectionStart(e.target.selectionStart ?? e.target.value.length);
          }}
          onSelect={e => setSelectionStart(e.currentTarget.selectionStart ?? e.currentTarget.value.length)}
          onKeyDown={handleKeyDown}
          placeholder={`Message #${channelName}… (Enter to send, @mention to tag)`}
          rows={1}
          style={{
            flex: 1, padding: '8px 10px', background: tokens.surface,
            color: tokens.text, border: `1px solid ${tokens.borderMedium}`,
            borderRadius: '6px', fontSize: '13px', resize: 'none',
            fontFamily: 'system-ui', outline: 'none', maxHeight: '120px',
          }}
        />
        <Button
          variant="primary"
          size="md"
          onClick={() => { const t = text.trim(); if (t) { onSend(t); setText(''); } }}
        >Send</Button>
      </div>
    </div>
  );
}

