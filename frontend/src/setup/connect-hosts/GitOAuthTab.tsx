import { useCallback, useEffect, useRef, useState } from 'react';
import { Button } from '@rakuensoftware/smoothgui';
import { apiFetch as api } from '../../api/client';
import { useVisibilityInterval } from '../../hooks/useVisibilityInterval';
import {
  PROVIDERS,
  connectHostsInput as input,
  sectionTitle,
  type OAuthProvider,
  type PendingOAuth,
} from './types';

export interface GitOAuthTabProps {
  busy: boolean;
  setBusy: (busy: boolean) => void;
  setErr: (err: string) => void;
  setMsg: (msg: string) => void;
  loadHosts: () => Promise<void>;
}

export default function GitOAuthTab({ busy, setBusy, setErr, setMsg, loadHosts }: GitOAuthTabProps) {
  const [provider, setProvider] = useState<OAuthProvider>('github');
  const [oauthHost, setOauthHost] = useState('');
  const [clientId, setClientId] = useState('');
  const [clientSecret, setClientSecret] = useState('');
  const [configured, setConfigured] = useState(false);
  // GitHub only: a client secret is set, so the seamless web (redirect) flow is
  // available — "Sign in with GitHub" goes straight to GitHub, no device code.
  const [webAvailable, setWebAvailable] = useState(false);
  const [pending, setPending] = useState<PendingOAuth | null>(null);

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

  return (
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
  );
}
