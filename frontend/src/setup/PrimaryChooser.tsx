import { useCallback, useEffect, useRef, useState } from 'react';
import { Button } from '@rakuensoftware/smoothgui';

/* Provider chooser — wizard page 1 AND the Models tab's "add model" first
 * window. Four supported providers, two shapes:
 *
 *   API key      → agent.add (Anthropic API, OpenAI-compatible API)
 *   Subscription → server-hosted OAuth CLI login (Claude / Codex "sign in with
 *                  your plan")
 *
 * Two modes select what the add means:
 *   'primary'  (wizard default) — the agent becomes the GLOBAL default (the one
 *              resolve_primary drives): agent.add --default, and the OAuth flow
 *              promotes the vendor agent via agent.set --default.
 *   'delegate' (Models tab) — a named roster entry, NOT the default: the API
 *              form collects a delegate name + roles, and the OAuth flow leaves
 *              the registered vendor agent unpromoted.
 *
 * Every write goes through an existing endpoint — /api/models/add,
 * /api/models/set, and the /api/models/oauth/* proxies — so there is no new
 * config surface. In primary mode, on success we also stamp the legacy
 * `provider` config breadcrumb so the wizard summary + header chip (which read
 * config, not the agent roster) reflect that a primary now exists.
 *
 * The subscription token is minted, vaulted, and refreshed entirely server-side:
 * only the verification URL, an optional device code, an opaque session handle,
 * and the login state ever reach the browser. */

type ApiKind = 'anthropic' | 'openai' | 'gemini';
type SubKind = 'claude-sub' | 'codex-sub' | 'gemini-sub';
type Kind = ApiKind | SubKind;

interface ApiSpec {
  kind: ApiKind;
  label: string;
  blurb: string;
  provider: string; // agent provider + `provider` config breadcrumb
  endpoint: string;
  model: string;
  keyHint: string;
}

interface SubSpec {
  kind: SubKind;
  label: string;
  blurb: string;
  vendor: 'claude' | 'codex' | 'gemini';
  provider: string; // `provider` config breadcrumb
}

const API_SPECS: ApiSpec[] = [
  {
    kind: 'anthropic',
    label: 'Anthropic API',
    blurb: 'Claude models via an api.anthropic.com key.',
    provider: 'anthropic',
    endpoint: 'https://api.anthropic.com/v1',
    model: 'claude-sonnet-4-6',
    keyHint: 'sk-ant-…',
  },
  {
    kind: 'openai',
    label: 'OpenAI-compatible or local',
    blurb: 'OpenAI or a local model endpoint. API key only when the provider requires one.',
    provider: 'openai',
    endpoint: 'https://api.openai.com/v1',
    model: 'gpt-5.5',
    keyHint: 'sk-…',
  },
  {
    kind: 'gemini',
    label: 'Gemini API',
    blurb: 'Gemini models via a Google AI Studio API key.',
    provider: 'gemini',
    endpoint: 'https://generativelanguage.googleapis.com/v1beta/openai',
    model: 'gemini-2.5-pro',
    keyHint: 'AIza…',
  },
];

const SUB_SPECS: SubSpec[] = [
  {
    kind: 'claude-sub',
    label: 'Claude Subscription',
    blurb: 'Sign in with your Claude plan — no API key, billed to your subscription.',
    vendor: 'claude',
    provider: 'claude',
  },
  {
    kind: 'codex-sub',
    label: 'Codex Subscription',
    blurb: 'Sign in with your ChatGPT/Codex plan — no API key.',
    vendor: 'codex',
    provider: 'codex',
  },
  {
    kind: 'gemini-sub',
    label: 'Gemini Subscription',
    blurb: 'Sign in with your Google/Gemini account — no API key.',
    vendor: 'gemini',
    provider: 'gemini',
  },
];

const input: React.CSSProperties = {
  width: '100%', boxSizing: 'border-box', padding: '7px 9px', borderRadius: 6,
  border: '1px solid var(--sg-border-medium)', fontSize: 13, fontFamily: 'ui-monospace, monospace',
};

function csrf(): string {
  try {
    if (typeof window !== 'undefined') return (window as { _csrf?: string })._csrf || '';
  } catch { /* ignore */ }
  return '';
}

async function postJSON<T>(url: string, body: unknown): Promise<T> {
  const r = await fetch(url, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json', 'X-CSRF-Token': csrf() },
    body: JSON.stringify(body),
  });
  let data: unknown = {};
  try { data = await r.json(); } catch { /* empty body */ }
  const d = (data ?? {}) as { error?: string };
  if (r.status < 200 || r.status >= 300 || d.error) {
    throw new Error(d.error || `request failed (${r.status})`);
  }
  return d as T;
}

// OAuth flow state for a subscription primary.
interface OauthState {
  session: string;
  url: string;
  code: string;          // device code to show (codex), '' otherwise
  needsCodeBack: boolean; // claude: operator pastes a code back
}

export interface PrimaryChooserProps {
  /** Called after the agent is fully configured (primary mode: and set as the
   * global default); the argument is the provider string ('primary' mode stamps
   * it into config as the legacy breadcrumb). */
  onConfigured: (provider: string) => void | Promise<void>;
  /** 'primary' (default): the wizard's add-and-make-default. 'delegate': the
   * Models tab's add — a named, non-default roster entry. */
  mode?: 'primary' | 'delegate';
}

export default function PrimaryChooser({ onConfigured, mode = 'primary' }: PrimaryChooserProps) {
  const delegate = mode === 'delegate';
  const [selected, setSelected] = useState<Kind | null>(null);
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState('');

  // API-key form fields (seeded when a card is chosen).
  const [endpoint, setEndpoint] = useState('');
  const [model, setModel] = useState('');
  const [apiKey, setApiKey] = useState('');
  // Delegate mode only: the roster name + delegation roles for the new agent.
  const [name, setName] = useState('');
  const [roles, setRoles] = useState('summarize,format,draft');
  // "Primary Agent Only": when checked the agent can ONLY be the primary, never a
  // delegate. Pre-checked for a Claude subscription (driving a personal Claude
  // plan as an automated delegate may breach Anthropic's terms); off for every
  // other agent. Persisted per-agent (agents.json `primary_only`).
  const [primaryOnly, setPrimaryOnly] = useState(false);

  // Subscription OAuth flow.
  const [oauth, setOauth] = useState<OauthState | null>(null);
  const [codeBack, setCodeBack] = useState('');
  const [polling, setPolling] = useState(false);
  const alive = useRef(true);
  useEffect(() => () => { alive.current = false; }, []);

  const apiSpec = API_SPECS.find((s) => s.kind === selected);
  const subSpec = SUB_SPECS.find((s) => s.kind === selected);

  const chooseApi = (spec: ApiSpec) => {
    setSelected(spec.kind);
    setEndpoint(spec.endpoint);
    setModel(spec.model);
    setApiKey('');
    setName(delegate ? `${spec.provider}-delegate` : '');
    setError('');
    setOauth(null);
    setPrimaryOnly(false); // API-key agents are delegate-eligible by default
  };
  const chooseSub = (spec: SubSpec) => {
    setSelected(spec.kind);
    setError('');
    setOauth(null);
    setCodeBack('');
    // A Claude subscription defaults to primary-only (ToS); Codex does not.
    setPrimaryOnly(spec.vendor === 'claude');
  };
  const reset = () => {
    setSelected(null); setError(''); setOauth(null); setCodeBack('');
    setBusy(false); setPolling(false);
  };

  // --- API-key agent: agent.add (primary mode adds --default) -------------
  const submitApi = async () => {
    if (!apiSpec) return;
    if (!endpoint.trim() || !model.trim() || ((apiSpec.kind === 'anthropic' || apiSpec.kind === 'gemini') && !apiKey.trim())) {
      setError((apiSpec.kind === 'anthropic' || apiSpec.kind === 'gemini') ? 'Endpoint, model, and API key are all required.' : 'Endpoint and model are required.');
      return;
    }
    if (delegate && !name.trim()) {
      setError('Give the delegate a name.');
      return;
    }
    setBusy(true);
    setError('');
    try {
      const args = [
        delegate ? name.trim() : apiSpec.provider, endpoint.trim(), model.trim(),
        '--provider', apiSpec.provider,
      ];
      if (apiKey.trim()) args.push('--key', apiKey.trim());
      if (delegate) {
        if (roles.trim()) args.push('--roles', roles.trim());
      } else {
        args.push('--default');
      }
      args.push('--primary-only', primaryOnly ? 'on' : 'off');
      await postJSON('/api/models/add', { args });
      await onConfigured(apiSpec.provider);
    } catch (e) {
      setError(e instanceof Error ? e.message : 'Could not add the agent.');
      setBusy(false);
    }
  };

  // --- Subscription agent: OAuth login (primary mode then agent.set --default)
  const pollOnce = useCallback(async (vendor: string, session: string): Promise<'pending' | 'authenticated' | 'failed'> => {
    try {
      const r = await postJSON<{ state?: string; agent?: string; error?: string }>(
        '/api/models/oauth/poll', { vendor, session });
      if (r.state === 'authenticated') {
        // Apply the operator's "Primary Agent Only" choice to the freshly
        // OAuth-registered agent (the server registers a claude subscription
        // primary-only by default; this honours an unchecked box so it can serve
        // as a delegate). Primary mode also promotes it to the global primary.
        const agent = r.agent || vendor;
        const setArgs = [agent, '--primary-only', primaryOnly ? 'on' : 'off'];
        if (!delegate) setArgs.push('--default');
        await postJSON('/api/models/set', { args: setArgs });
        return 'authenticated';
      }
      if (r.state === 'failed') { setError(r.error || 'Login failed or timed out.'); return 'failed'; }
      return 'pending';
    } catch (e) {
      setError(e instanceof Error ? e.message : 'Poll failed.');
      return 'failed';
    }
  }, [delegate, primaryOnly]);

  const runPoll = useCallback(async (vendor: string, session: string, provider: string) => {
    setPolling(true);
    for (let i = 0; i < 120 && alive.current; i++) {
      const state = await pollOnce(vendor, session);
      if (!alive.current) return;
      if (state === 'authenticated') { setPolling(false); await onConfigured(provider); return; }
      if (state === 'failed') { setPolling(false); return; }
      await new Promise((res) => setTimeout(res, 3000));
    }
    if (alive.current) { setPolling(false); setError('Timed out waiting for sign-in.'); }
  }, [pollOnce, onConfigured]);

  const startSub = async () => {
    if (!subSpec) return;
    setBusy(true);
    setError('');
    try {
      const r = await postJSON<{ url: string; code?: string; session: string; needs_code_back?: boolean }>(
        '/api/models/oauth/start', { vendor: subSpec.vendor });
      const st: OauthState = {
        session: r.session, url: r.url, code: r.code || '', needsCodeBack: !!r.needs_code_back,
      };
      setOauth(st);
      setBusy(false);
      // Codex surfaces a device code and needs no code-back — start polling
      // immediately. Claude waits for the operator to paste a code back first.
      if (!st.needsCodeBack) void runPoll(subSpec.vendor, st.session, subSpec.provider);
    } catch (e) {
      setError(e instanceof Error ? e.message : 'Could not start sign-in.');
      setBusy(false);
    }
  };

  const submitCodeBack = async () => {
    if (!subSpec || !oauth) return;
    if (!codeBack.trim()) { setError('Paste the code shown on the authorization page.'); return; }
    setBusy(true);
    setError('');
    try {
      await postJSON('/api/models/oauth/code', {
        vendor: subSpec.vendor, session: oauth.session, code: codeBack.trim(),
      });
      setBusy(false);
      void runPoll(subSpec.vendor, oauth.session, subSpec.provider);
    } catch (e) {
      setError(e instanceof Error ? e.message : 'Could not submit the code.');
      setBusy(false);
    }
  };

  // --- render -------------------------------------------------------------
  if (!selected) {
    return (
      <div style={{ display: 'grid', gap: 10, marginBottom: 14 }}>
        <p style={{ fontSize: 13, color: 'var(--sg-text-muted)', margin: '0 0 2px' }}>
          {delegate
            ? 'Pick the provider for this delegate.'
            : 'Pick the primary model aimee drives. You can change it later on the Models tab.'}
        </p>
        {API_SPECS.map((s) => (
          <button key={s.kind} onClick={() => chooseApi(s)} style={cardStyle}>
            <span style={cardTitle}>{s.label}</span>
            <span style={cardBlurb}>{s.blurb}</span>
          </button>
        ))}
        {SUB_SPECS.map((s) => (
          <button key={s.kind} onClick={() => chooseSub(s)} style={cardStyle}>
            <span style={cardTitle}>{s.label}</span>
            <span style={cardBlurb}>{s.blurb}</span>
          </button>
        ))}
      </div>
    );
  }

  return (
    <div style={{ marginBottom: 14 }}>
      <Button variant="default" onClick={reset} style={{ marginBottom: 12 }} disabled={busy || polling}>
        ← Choose a different {delegate ? 'provider' : 'primary'}
      </Button>

      {apiSpec && (
        <div style={{ display: 'grid', gap: 12 }}>
          <div style={{ fontSize: 15, fontWeight: 700 }}>{apiSpec.label}</div>
          {delegate && (
            <>
              <Field label="Delegate name">
                <input style={input} value={name} onChange={(e) => setName(e.target.value)}
                  placeholder={`${apiSpec.provider}-delegate`} />
              </Field>
              <Field label="Roles (comma-separated)">
                <input style={input} value={roles} onChange={(e) => setRoles(e.target.value)} />
              </Field>
            </>
          )}
          <Field label="Endpoint">
            <input style={input} value={endpoint} onChange={(e) => setEndpoint(e.target.value)} placeholder={apiSpec.endpoint} />
          </Field>
          <Field label="Model">
            <input style={input} value={model} onChange={(e) => setModel(e.target.value)} placeholder={apiSpec.model} />
          </Field>
          <Field label={apiSpec.kind === 'openai' ? 'API key (optional)' : 'API key'}>
            <input style={input} type="password" autoComplete="off" value={apiKey}
              onChange={(e) => setApiKey(e.target.value)} placeholder={apiSpec.keyHint} />
          </Field>
          <div style={{ fontSize: 11.5, color: 'var(--sg-text-faint)' }}>
            The key is sealed into aimee-server’s vault — it is never stored in the browser or in agents.json.
          </div>
          <PrimaryOnlyToggle checked={primaryOnly} disabled={busy} onChange={setPrimaryOnly} />
          <div>
            <Button variant="primary" disabled={busy} onClick={submitApi}>
              {busy ? 'Saving…' : delegate ? 'Add delegate' : 'Save & set as primary'}
            </Button>
          </div>
        </div>
      )}

      {subSpec && (
        <div style={{ display: 'grid', gap: 12 }}>
          <div style={{ fontSize: 15, fontWeight: 700 }}>{subSpec.label}</div>
          {!oauth ? (
            <>
              <p style={{ fontSize: 13, color: 'var(--sg-text-muted)', margin: 0, lineHeight: 1.5 }}>
                aimee installs the {subSpec.vendor} CLI on the server and starts a login. You’ll get a
                link to authorize in your browser. This can take up to a minute on first run.
              </p>
              <PrimaryOnlyToggle checked={primaryOnly} disabled={busy} onChange={setPrimaryOnly} />
              <div>
                <Button variant="primary" disabled={busy} onClick={startSub}>
                  {busy ? 'Starting…' : `Sign in with ${subSpec.label}`}
                </Button>
              </div>
            </>
          ) : (
            <div style={{ display: 'grid', gap: 10 }}>
              <div style={{ fontSize: 13, color: 'var(--sg-text-muted)' }}>
                1. Open this link and authorize:
                <div style={{ marginTop: 4 }}>
                  <a href={oauth.url} target="_blank" rel="noreferrer" style={{ color: 'var(--sg-success-dark)', wordBreak: 'break-all' }}>
                    {oauth.url}
                  </a>
                </div>
              </div>
              {oauth.code && (
                <div style={{ fontSize: 13, color: 'var(--sg-text-muted)' }}>
                  2. Enter this one-time code on that page:{' '}
                  <code style={{ background: 'var(--sg-surface-sunken)', padding: '2px 6px', borderRadius: 4, fontWeight: 700 }}>{oauth.code}</code>
                </div>
              )}
              {oauth.needsCodeBack && !polling && (
                <div style={{ display: 'grid', gap: 6 }}>
                  <div style={{ fontSize: 13, color: 'var(--sg-text-muted)' }}>
                    {oauth.code ? '3.' : '2.'} After authorizing, paste the code shown back here:
                  </div>
                  <input style={input} value={codeBack} onChange={(e) => setCodeBack(e.target.value)} placeholder="paste code" />
                  <div>
                    <Button variant="primary" disabled={busy} onClick={submitCodeBack}>
                      {busy ? 'Submitting…' : 'Submit code'}
                    </Button>
                  </div>
                </div>
              )}
              {polling && (
                <div style={{ fontSize: 13, color: 'var(--sg-success-dark)' }}>⏳ Waiting for sign-in to complete…</div>
              )}
            </div>
          )}
        </div>
      )}

      {error && (
        <div style={{ marginTop: 12, fontSize: 12.5, color: 'var(--sg-danger)', background: 'var(--sg-danger-bg)', border: '1px solid var(--sg-danger-bg)', borderRadius: 6, padding: '8px 10px' }}>
          {error}
        </div>
      )}
    </div>
  );
}

const cardStyle: React.CSSProperties = {
  display: 'flex', flexDirection: 'column', gap: 3, textAlign: 'left', padding: '11px 13px',
  borderRadius: 9, border: '1px solid var(--sg-border-medium)', background: 'var(--sg-surface-alt)', cursor: 'pointer',
};
const cardTitle: React.CSSProperties = { fontSize: 14, fontWeight: 700, color: 'var(--sg-text)' };
const cardBlurb: React.CSSProperties = { fontSize: 12, color: 'var(--sg-text-secondary)' };

function Field({ label, children }: { label: string; children: React.ReactNode }) {
  return (
    <label style={{ display: 'block' }}>
      <div style={{ fontSize: 12.5, fontWeight: 600, marginBottom: 3 }}>{label}</div>
      {children}
    </label>
  );
}

// "Primary Agent Only" checkbox shown in every add flow. Checked = this agent can
// only be the primary and is never routed as a delegate; unchecked = it may serve
// as a delegate. Pre-checked for a Claude subscription (see PrimaryChooser).
function PrimaryOnlyToggle(
  { checked, disabled, onChange }:
  { checked: boolean; disabled?: boolean; onChange: (v: boolean) => void },
) {
  return (
    <label style={{ display: 'flex', alignItems: 'flex-start', gap: 8, fontSize: 12.5, color: 'var(--sg-text-muted)', cursor: disabled ? 'default' : 'pointer' }}>
      <input type="checkbox" checked={checked} disabled={disabled}
        onChange={(e) => onChange(e.target.checked)} style={{ marginTop: 2 }} />
      <span>
        <strong style={{ color: 'var(--sg-text)' }}>Primary Agent Only</strong> — use only as the primary,
        never as a delegate. Recommended for a Claude subscription: driving a personal Claude plan as
        an automated delegate may breach Anthropic’s terms.
      </span>
    </label>
  );
}
