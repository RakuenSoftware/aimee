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

