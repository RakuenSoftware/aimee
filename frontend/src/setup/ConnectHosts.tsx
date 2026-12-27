import { useCallback, useEffect, useRef, useState } from 'react';
import { Button } from '@rakuensoftware/smoothgui';
import { apiFetch as api } from '../api/client';
import GitOAuthTab from './connect-hosts/GitOAuthTab';
import GitTokenTab from './connect-hosts/GitTokenTab';
import GitSshKeyTab from './connect-hosts/GitSshKeyTab';
import { METHODS, type AuthMethod } from './connect-hosts/types';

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

export default function ConnectHosts({ onDone, onHostsChanged, doneLabel }: ConnectHostsProps) {
  const [hosts, setHosts] = useState<string[]>([]);
  const [busy, setBusy] = useState(false);
  const [err, setErr] = useState('');
  const [msg, setMsg] = useState('');

  // The auth method the user has chosen; only this method's fields are shown.
  // Switching tabs unmounts the previous tab so sensitive material never lingers in state.
  const [authMethod, setAuthMethod] = useState<AuthMethod>('oauth');
  const mountedRef = useRef(true);

  useEffect(() => {
    mountedRef.current = true;
    return () => {
      mountedRef.current = false;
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

  useEffect(() => {
    void loadHosts();
  }, [loadHosts]);

  // Consume the web-flow callback result (?git=github / ?git_error=…) once, then
  // strip it from the URL so a reload doesn't re-show it.
  useEffect(() => {
    if (typeof window === 'undefined') return;
    const q = new URLSearchParams(window.location.search);
    if (!q.has('git') && !q.has('git_error')) return;
    if (q.get('git') === 'github') {
      setMsg('GitHub connected.');
      void loadHosts();
    }
    const e = q.get('git_error');
    if (e) setErr(`GitHub sign-in failed: ${e}`);
    q.delete('git');
    q.delete('git_error');
    const qs = q.toString();
    window.history.replaceState({}, '', window.location.pathname + (qs ? `?${qs}` : '') + window.location.hash);
  }, [loadHosts]);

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
                setAuthMethod(m.id);
                setErr('');
                setMsg('');
              }}>
              {m.label}
            </button>
          ))}
        </div>
        <div style={{ fontSize: 11.5, color: 'var(--sg-text-faint)' }}>
          {METHODS.find((m) => m.id === authMethod)?.hint}
        </div>
      </div>

      {authMethod === 'oauth' && (
        <GitOAuthTab busy={busy} setBusy={setBusy} setErr={setErr} setMsg={setMsg} loadHosts={loadHosts} />
      )}
      {authMethod === 'token' && (
        <GitTokenTab hosts={hosts} busy={busy} setBusy={setBusy} setErr={setErr} setMsg={setMsg} loadHosts={loadHosts} />
      )}
      {authMethod === 'ssh' && (
        <GitSshKeyTab busy={busy} setBusy={setBusy} setErr={setErr} setMsg={setMsg} />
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

const methodTab: React.CSSProperties = {
  padding: '6px 14px', borderRadius: 7, border: '1px solid var(--sg-border-medium)', background: 'var(--sg-surface-alt)',
  color: 'var(--sg-text-muted)', cursor: 'pointer', fontSize: 13, fontWeight: 600,
};
const methodTabActive: React.CSSProperties = {
  ...methodTab, background: 'var(--sg-success-dark)', borderColor: 'var(--sg-success-dark)', color: 'var(--sg-surface)',
};
