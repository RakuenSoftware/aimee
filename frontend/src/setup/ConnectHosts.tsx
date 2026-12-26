import { useCallback, useEffect, useRef, useState } from 'react';
import { Button } from '@rakuensoftware/smoothgui';
import { apiFetch as api } from '../api/client';
import { useVisibilityInterval } from '../hooks/useVisibilityInterval';

/* Wizard — Connection (git hosts). Authenticate aimee-server to the git hosts it
 * will clone from, so the next step (Workspaces & projects) can enumerate + clone
 * private repos. The user first PICKS one auth method, then sees only that
 * method's fields (avoids the "which of these three do I fill in?" confusion).
 * All three go via the /api/git/* routes (which forward to aimee-server's sealed
 * vault — tokens/keys are write-only, never read back):
 *
 *  • OAuth device flow — GitHub, GitLab, or Gitea/Forgejo (needs an OAuth App
 *    client ID for the chosen provider/host; the client ID is public).
 *  • Per-host access token — any host/provider (incl. Bitbucket over HTTPS).
 *  • SSH private key — for git over SSH (the only way in for a host that offers
 *    SSH-key access only; add the repo by its SSH URL, git@host:owner/repo.git).
 *
 * Optional step: public repos clone without any of this. GitHub uses its dedicated
 * /api/git/oauth/github/* routes; GitLab/Gitea use the generic
 * /api/git/oauth/device/* routes with a {provider, host} selector. */

type OAuthProvider = 'github' | 'gitlab' | 'gitea';

// Which credential the user is setting up. They pick one; only its fields show.
type AuthMethod = 'oauth' | 'token' | 'ssh';

const METHODS: { id: AuthMethod; label: string; hint: string }[] = [
  { id: 'oauth', label: 'OAuth sign-in', hint: 'Sign in to GitHub, GitLab, or Gitea/Forgejo.' },
  { id: 'token', label: 'Access token', hint: 'An HTTPS access token for any host (incl. Bitbucket).' },
  { id: 'ssh', label: 'SSH key', hint: 'A private key for git over SSH (git@host:owner/repo.git).' },
];

interface ProviderMeta {
  label: string;
  needsHost: boolean;
  defaultHost: string;
  appHelp: React.ReactNode;
}

const PROVIDERS: Record<OAuthProvider, ProviderMeta> = {
  github: {
    label: 'GitHub',
    needsHost: false,
    defaultHost: 'github.com',
    appHelp: (
      <>
        Create a GitHub OAuth App (
        <a href="https://github.com/settings/developers" target="_blank" rel="noreferrer">github.com/settings/developers</a>
        {' '}→ New OAuth App). Set the <b>Authorization callback URL</b> to this server’s{' '}
        <code>/api/git/oauth/github/callback</code>, then paste the <b>Client ID</b> and a{' '}
        <b>Client secret</b> for one-click sign-in. (Secret omitted → device-code sign-in instead.)
      </>
    ),
  },
  gitlab: {
    label: 'GitLab',
    needsHost: true,
    defaultHost: 'gitlab.com',
    appHelp: (
      <>
        Create a GitLab application (User Settings → Applications, or Admin → Applications) with the{' '}
        <b>read_api</b> + <b>read_repository</b> scopes and no redirect URI, then paste its{' '}
        <b>Application ID</b>.
      </>
    ),
  },
  gitea: {
    label: 'Gitea / Forgejo',
    needsHost: true,
    defaultHost: '',
    appHelp: (
      <>
        Create an OAuth2 application (Settings → Applications) on your Gitea/Forgejo instance, then
        paste its <b>Client ID</b>. Requires Gitea ≥ 1.19 (device flow support).
      </>
    ),
  },
};

export interface ConnectHostsProps {
  /** Continue to the next wizard step (or close the modal when reused stand-alone). */
  onDone: () => void;
  /** Called whenever the connected-host set changes, with the new count (lets the
   * wizard refresh its readiness/summary without a reload). */
  onHostsChanged?: (count: number) => void;
  /** Label for the done button. Defaults to the wizard's Continue wording; a
   * stand-alone host (e.g. the Projects modal) passes e.g. "Done". */
  doneLabel?: string;
}

interface Pending {
  code: string;
  uri: string;
  provider: OAuthProvider;
  host: string;
}

export default function ConnectHosts({ onDone, onHostsChanged, doneLabel }: ConnectHostsProps) {
  const [hosts, setHosts] = useState<string[]>([]);
  const [busy, setBusy] = useState(false);
  const [err, setErr] = useState('');
  const [msg, setMsg] = useState('');

  // The auth method the user has chosen; only this method's fields are shown.
  const [authMethod, setAuthMethod] = useState<AuthMethod>('oauth');

  const [credHost, setCredHost] = useState('');
  const [credToken, setCredToken] = useState('');
  const [sshKey, setSshKey] = useState('');

  // OAuth (device flow) — provider-generic.
  const [provider, setProvider] = useState<OAuthProvider>('github');
  const [oauthHost, setOauthHost] = useState('');
  const [clientId, setClientId] = useState('');
  const [clientSecret, setClientSecret] = useState('');
  const [configured, setConfigured] = useState(false);
  // GitHub only: a client secret is set, so the seamless web (redirect) flow is
  // available — "Sign in with GitHub" goes straight to GitHub, no device code.
  const [webAvailable, setWebAvailable] = useState(false);
  const [pending, setPending] = useState<Pending | null>(null);

  const meta = PROVIDERS[provider];
  // The host this provider's flow targets (github ignores host; gitlab defaults).
  const effHost = provider === 'github' ? '' : oauthHost.trim() || meta.defaultHost;

  const mountedRef = useRef(true);
  const configReqRef = useRef(0);
  const configAbortRef = useRef<AbortController | null>(null);
  const pendingGenRef = useRef(0);

  useEffect(() => {
    mountedRef.current = true;
    return () => {
      mountedRef.current = false;
      ++pendingGenRef.current;
      ++configReqRef.current;
      configAbortRef.current?.abort();
    };
  }, []);

  const loadHosts = useCallback(async () => {
    try {
      const r = await api('/api/git/credentials', { method: 'GET' });
      const d = await r.json();
      if (mountedRef.current && r.ok) {
        const hs: string[] = d.hosts || [];
        setHosts(hs);
        onHostsChanged?.(hs.length);
      }
    } catch {
      /* server unavailable — leave list empty */
    }
  }, [onHostsChanged]);

  // Config (client ID) for the current provider/host. GitHub has its own route;
  // GitLab/Gitea share the device route with a provider+host query.
  const loadConfig = useCallback(async () => {
    configAbortRef.current?.abort();
    const controller = new AbortController();
    configAbortRef.current = controller;
    const reqId = ++configReqRef.current;
    setConfigured(false);
    setClientId('');
    setWebAvailable(false);
    try {
      const path =
        provider === 'github'
          ? '/api/git/oauth/github/config'
          : `/api/git/oauth/device/config?provider=${provider}&host=${encodeURIComponent(effHost)}`;
      const r = await api(path, { method: 'GET', signal: controller.signal });
      const d = await r.json();
      if (!mountedRef.current || controller.signal.aborted || reqId !== configReqRef.current) return;
      if (r.ok) {
        setConfigured(!!d.configured);
        setClientId(d.client_id || '');
        setWebAvailable(provider === 'github' && !!d.web);
      }
    } catch {
      /* leave unconfigured */
    }
  }, [provider, effHost]);

  useEffect(() => {
    loadHosts();
  }, [loadHosts]);
  useEffect(() => {
    if (!meta.needsHost) {
      void loadConfig();
      return;
    }
    const timer = window.setTimeout(() => { void loadConfig(); }, 250);
    return () => {
      window.clearTimeout(timer);
      configAbortRef.current?.abort();
    };
  }, [loadConfig, meta.needsHost]);

  // Consume the web-flow callback result (?git=github / ?git_error=…) once, then
  // strip it from the URL so a reload doesn't re-show it.
  useEffect(() => {
    if (typeof window === 'undefined') return;
    const q = new URLSearchParams(window.location.search);
    if (!q.has('git') && !q.has('git_error')) return;
    if (q.get('git') === 'github') {
      setMsg('GitHub connected.');
      loadHosts();
    }
    const e = q.get('git_error');
    if (e) setErr(`GitHub sign-in failed: ${e}`);
    q.delete('git');
    q.delete('git_error');
    const qs = q.toString();
    window.history.replaceState({}, '', window.location.pathname + (qs ? `?${qs}` : '') + window.location.hash);
  }, [loadHosts]);

  // Device-flow poll: once a user code is shown, poll the right endpoint until the
  // user authorizes (or it errors). Visibility-aware with refreshOnFocus so polls
  // pause while the tab is hidden and fire immediately when the user returns from
  // the OAuth provider tab.
  const pollErrorsRef = useRef(0);
  const pollInFlightRef = useRef(false);
  useEffect(() => {
    pollErrorsRef.current = 0;
    ++pendingGenRef.current;
  }, [pending]);

  useVisibilityInterval(
    () => {
      if (!pending || pollInFlightRef.current) return;
      const gen = pendingGenRef.current;
      pollInFlightRef.current = true;
      void (async () => {
        try {
          const r =
            pending.provider === 'github'
              ? await api('/api/git/oauth/github/poll', { method: 'POST' })
              : await api('/api/git/oauth/device/poll', {
                  method: 'POST',
                  body: JSON.stringify({ provider: pending.provider, host: pending.host }),
                });
          const d = await r.json().catch(() => ({}) as Record<string, unknown>);
          if (!mountedRef.current || gen !== pendingGenRef.current) return;
          if (!r.ok) {
            setPending(null);
            setErr(String(d.error || `sign-in failed (${r.status})`));
            return;
          }
          pollErrorsRef.current = 0;
          if (d.status === 'done') {
            setPending(null);
            setMsg(`${PROVIDERS[pending.provider].label} connected.`);
            await loadHosts();
          } else if (d.status === 'error') {
            setPending(null);
            setErr(String(d.error || 'sign-in failed'));
          } else if (d.status !== 'pending') {
            // An unrecognised body is a contract break, not progress.
            setPending(null);
            setErr('unexpected response from the sign-in poll');
          }
        } catch {
          if (!mountedRef.current || gen !== pendingGenRef.current) return;
          // Genuinely transient (server restart, dropped connection): retry, but
          // do not retry forever in silence.
          if (++pollErrorsRef.current >= 12) {
            setPending(null);
            setErr('lost contact with the server while waiting for sign-in');
          }
        } finally {
          pollInFlightRef.current = false;
        }
      })();
    },
    pending ? 5000 : null,
    { refreshOnFocus: true },
  );

  async function saveConfig() {
    if (!clientId.trim()) return;
    setBusy(true);
    setErr('');
    try {
      const r =
        provider === 'github'
          ? await api('/api/git/oauth/github/config', {
              method: 'POST',
              body: JSON.stringify(
                clientSecret.trim()
                  ? { client_id: clientId.trim(), client_secret: clientSecret.trim() }
                  : { client_id: clientId.trim() },
              ),
            })
          : await api('/api/git/oauth/device/config', {
              method: 'POST',
              body: JSON.stringify({ provider, host: effHost, client_id: clientId.trim() }),
            });
      const d = await r.json();
      if (!r.ok) setErr(d.error || 'could not save client ID');
      else {
        setClientSecret(''); // never keep the secret in component state after save
        await loadConfig();
      }
    } finally {
      setBusy(false);
    }
  }

  // GitHub web (redirect) flow: hand the browser off to GitHub's authorize page.
  // GitHub sends it back to /api/git/oauth/github/callback, which stores the token
  // and redirects here with ?git=github.
  async function startWebSignIn() {
    setErr('');
    setMsg('');
    try {
      const r = await api('/api/git/oauth/github/web/start', { method: 'POST' });
      const d = await r.json();
      if (!r.ok || !d.authorize_url) {
        setErr(d.error || 'GitHub sign-in unavailable');
        return;
      }
      window.location.href = d.authorize_url;
    } catch {
      setErr('aimee-server unavailable');
    }
  }

  async function startSignIn() {
    setErr('');
    setMsg('');
    if (meta.needsHost && !effHost) {
      setErr('Enter the host for this provider.');
      return;
    }
    try {
      const r =
        provider === 'github'
          ? await api('/api/git/oauth/github/start', { method: 'POST' })
          : await api('/api/git/oauth/device/start', {
              method: 'POST',
              body: JSON.stringify({ provider, host: effHost }),
            });
      const d = await r.json();
      if (!r.ok) {
        setErr(d.error || 'sign-in unavailable');
        return;
      }
      setPending({
        code: d.user_code || '',
        uri: d.verification_uri || '',
        provider,
        host: effHost,
      });
    } catch {
      setErr('aimee-server unavailable');
    }
  }

  async function addCred() {
    if (!credHost.trim() || !credToken.trim()) return;
    setBusy(true);
    setErr('');
    setMsg('');
    try {
      const r = await api('/api/git/credentials', {
        method: 'POST',
        body: JSON.stringify({ host: credHost.trim(), token: credToken.trim() }),
      });
      const d = await r.json();
      if (!r.ok) setErr(d.error || 'could not save credential');
      else {
        setCredHost('');
        setCredToken('');
        setMsg('Token saved.');
        await loadHosts();
      }
    } finally {
      setBusy(false);
    }
  }

  async function removeCred(host: string) {
    setBusy(true);
    setErr('');
    try {
      const r = await api('/api/git/credentials', {
        method: 'DELETE',
        body: JSON.stringify({ host }),
      });
      if (!r.ok) {
        const d = await r.json().catch(() => ({}));
        setErr(d.error || 'could not remove credential');
      } else {
        await loadHosts();
      }
    } finally {
      setBusy(false);
    }
  }

  async function addSSHKey() {
    if (!sshKey.trim()) return;
    setBusy(true);
    setErr('');
    setMsg('');
    try {
      const r = await api('/api/git/sshkey', {
        method: 'POST',
        body: JSON.stringify({ ssh_key: sshKey }),
      });
      const d = await r.json().catch(() => ({}));
      // Always drop the key from component state once it has left the browser —
      // never leave private-key material sitting in React state / the textarea.
      setSshKey('');
      if (!r.ok) setErr(d.error || 'could not save SSH key');
      else setMsg('SSH key saved.');
    } finally {
      setBusy(false);
    }
  }

  async function removeSSHKey() {
    setBusy(true);
    setErr('');
    setMsg('');
    try {
      const r = await api('/api/git/sshkey', { method: 'DELETE' });
      const d = await r.json().catch(() => ({}));
      setSshKey('');
      if (!r.ok) setErr(d.error || 'could not clear SSH key');
      else setMsg('SSH key cleared.');
    } finally {
      setBusy(false);
    }
  }

  return (
    <div style={{ display: 'grid', gap: 14, marginBottom: 8 }}>
      <div style={{ fontSize: 12.5, color: 'var(--sg-text-muted)', lineHeight: 1.5 }}>
        Connect the git hosts aimee should clone from. You can skip this and still clone public
        repositories — connect private hosts here or later. Tokens and keys are stored server-side
        and never shown again.
      </div>

      {/* Auth-method picker: choose one, then only its fields are shown. */}
      <div style={{ display: 'grid', gap: 6 }}>
        <div role="tablist" aria-label="Authentication method" style={{ display: 'flex', gap: 6, flexWrap: 'wrap' }}>
          {METHODS.map((m) => (
            <button key={m.id} role="tab" aria-selected={authMethod === m.id}
              style={authMethod === m.id ? methodTabActive : methodTab}
              onClick={() => {
                // Drop any sensitive material typed into the method we're leaving —
                // don't keep a private key / token sitting in state behind a hidden tab.
                setAuthMethod(m.id); setErr(''); setMsg(''); setPending(null);
                setSshKey(''); setCredToken('');
              }}>
              {m.label}
            </button>
          ))}
        </div>
        <div style={{ fontSize: 11.5, color: 'var(--sg-text-faint)' }}>
          {METHODS.find((m) => m.id === authMethod)?.hint}
        </div>
      </div>

      {/* OAuth device flow */}
      {authMethod === 'oauth' && (
      <section style={{ display: 'grid', gap: 8 }}>
        <div style={sectionTitle}>Sign in with OAuth</div>
        <div style={{ display: 'flex', gap: 8, flexWrap: 'wrap', alignItems: 'center' }}>
          <select style={{ ...input, width: 150 }} value={provider}
            onChange={(e) => { setProvider(e.target.value as OAuthProvider); setPending(null); setErr(''); setMsg(''); }}>
            {(Object.keys(PROVIDERS) as OAuthProvider[]).map((p) => (
              <option key={p} value={p}>{PROVIDERS[p].label}</option>
            ))}
          </select>
          {meta.needsHost && (
            <input style={{ ...input, flex: 1, minWidth: 160 }}
              placeholder={`host (e.g. ${meta.defaultHost || 'gitea.example.com'})`}
              value={oauthHost} onChange={(e) => setOauthHost(e.target.value)} />
          )}
          <Button
            variant="primary"
            style={configured ? undefined : { background: 'var(--sg-text-faint)', borderColor: 'var(--sg-text-faint)' }}
            disabled={busy || !!pending || !configured}
            onClick={provider === 'github' && webAvailable ? startWebSignIn : startSignIn}
          >
            {provider === 'github' && webAvailable ? 'Sign in with GitHub' : 'Sign in'}
          </Button>
        </div>
        {!configured && !pending && (
          <div style={{ fontSize: 11.5, color: 'var(--sg-warning-dark)' }}>
            No {meta.label} sign-in is configured on this server yet — set an OAuth App Client ID
            below to enable it.
          </div>
        )}
        {pending && (
          <div style={{ fontSize: 12.5, color: 'var(--sg-text-muted)' }}>
            Go to <a href={pending.uri} target="_blank" rel="noreferrer">{pending.uri}</a> and enter{' '}
            <code style={{ background: 'var(--sg-border-light)', padding: '2px 6px', borderRadius: 4, fontWeight: 600 }}>{pending.code}</code>
            <span style={{ color: 'var(--sg-text-faint)' }}> — waiting…</span>
          </div>
        )}
        <details style={{ fontSize: 12, color: 'var(--sg-text-secondary)' }} open={!configured}>
          <summary style={{ cursor: 'pointer' }}>
            {meta.label} OAuth App {configured ? '(configured ✓ — click to change)' : '— set this to enable sign-in'}
          </summary>
          <div style={{ marginTop: 6 }}>
            <div style={{ marginBottom: 4 }}>{meta.appHelp}</div>
            <div style={{ display: 'flex', gap: 8, flexWrap: 'wrap', alignItems: 'center' }}>
              <input style={{ ...input, flex: 1, minWidth: 200 }} placeholder={`${meta.label} OAuth App Client ID`}
                value={clientId} onChange={(e) => setClientId(e.target.value)} />
              {provider === 'github' && (
                <input style={{ ...input, flex: 1, minWidth: 200 }} type="password" autoComplete="off"
                  placeholder="Client secret (optional — enables one-click)"
                  value={clientSecret} onChange={(e) => setClientSecret(e.target.value)} />
              )}
              <Button variant="default" disabled={busy || !clientId.trim() || (meta.needsHost && !effHost)}
                onClick={saveConfig}>Save</Button>
            </div>
          </div>
        </details>
      </section>
      )}

      {/* Per-host access token */}
      {authMethod === 'token' && (
      <section style={{ display: 'grid', gap: 8 }}>
        <div style={sectionTitle}>Access token</div>
        <div style={{ fontSize: 11.5, color: 'var(--sg-text-faint)' }}>
          An HTTPS access token for any host/provider (GitHub, GitLab, Gitea, Bitbucket…). One per host.
        </div>
        <div style={{ display: 'flex', gap: 8, flexWrap: 'wrap', alignItems: 'center' }}>
          <input style={{ ...input, flex: 1, minWidth: 160 }} placeholder="host (e.g. github.com, gitlab.com)"
            value={credHost} onChange={(e) => setCredHost(e.target.value)} />
          <input style={{ ...input, flex: 2, minWidth: 200 }} type="password" autoComplete="off"
            placeholder="access token" value={credToken} onChange={(e) => setCredToken(e.target.value)} />
          <Button variant="default" disabled={busy || !credHost.trim() || !credToken.trim()} onClick={addCred}>Save</Button>
        </div>
        {hosts.length > 0 && (
          <div style={{ display: 'grid', gap: 4 }}>
            {hosts.map((h) => (
              <div key={h} style={{ display: 'flex', alignItems: 'center', gap: 8 }}>
                <span style={{ fontSize: 13, fontFamily: 'monospace', flex: 1 }}>{h}</span>
                <span style={{ fontSize: 11, color: 'var(--sg-success-dark)' }}>● token set</span>
                <Button variant="danger" disabled={busy}
                  onClick={() => removeCred(h)}>remove</Button>
              </div>
            ))}
          </div>
        )}
      </section>
      )}

      {/* SSH key */}
      {authMethod === 'ssh' && (
      <section style={{ display: 'grid', gap: 8 }}>
        <div style={sectionTitle}>SSH private key</div>
        <div style={{ fontSize: 11.5, color: 'var(--sg-text-faint)' }}>
          Paste an <b>unencrypted</b> OpenSSH/PEM private key (no passphrase). It is sealed
          server-side in your encrypted vault and never shown again. Add the repo by its{' '}
          <b>SSH URL</b> (<code>git@host:owner/repo.git</code>) so this key is used.
        </div>
        <textarea style={{ ...input, width: '100%', minHeight: 100, fontFamily: 'monospace' }}
          placeholder={'-----BEGIN OPENSSH PRIVATE KEY-----\n…\n-----END OPENSSH PRIVATE KEY-----'}
          value={sshKey} onChange={(e) => setSshKey(e.target.value)} />
        <div style={{ display: 'flex', gap: 8, flexWrap: 'wrap' }}>
          <Button variant="default" disabled={busy || !sshKey.trim()} onClick={addSSHKey}>Save SSH key</Button>
          <Button variant="danger" disabled={busy}
            onClick={removeSSHKey}>Clear SSH key</Button>
        </div>
      </section>
      )}

      {err && <div style={{ fontSize: 12.5, color: 'var(--sg-danger-dark)' }}>{err}</div>}
      {msg && <div style={{ fontSize: 12.5, color: 'var(--sg-success-dark)' }}>{msg}</div>}

      <div>
        <Button variant="primary" onClick={onDone}>
          {doneLabel ?? (hosts.length > 0 ? 'Continue' : 'Continue without connecting')}
        </Button>
      </div>
    </div>
  );
}

const sectionTitle: React.CSSProperties = { fontSize: 14, fontWeight: 700, color: 'var(--sg-text)' };
const input: React.CSSProperties = {
  boxSizing: 'border-box', padding: '7px 9px', borderRadius: 6,
  border: '1px solid var(--sg-border-medium)', fontSize: 13, fontFamily: 'ui-monospace, monospace',
};
const methodTab: React.CSSProperties = {
  padding: '6px 14px', borderRadius: 7, border: '1px solid var(--sg-border-medium)', background: 'var(--sg-surface-alt)',
  color: 'var(--sg-text-muted)', cursor: 'pointer', fontSize: 13, fontWeight: 600,
};
const methodTabActive: React.CSSProperties = {
  ...methodTab, background: 'var(--sg-success-dark)', borderColor: 'var(--sg-success-dark)', color: 'var(--sg-surface)',
};
