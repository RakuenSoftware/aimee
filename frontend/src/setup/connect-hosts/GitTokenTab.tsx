import { useState } from 'react';
import { Button } from '@rakuensoftware/smoothgui';
import { apiFetch as api } from '../../api/client';
import { connectHostsInput as input, sectionTitle } from './types';

export interface GitTokenTabProps {
  hosts: string[];
  busy: boolean;
  setBusy: (busy: boolean) => void;
  setErr: (err: string) => void;
  setMsg: (msg: string) => void;
  loadHosts: () => Promise<void>;
}

export default function GitTokenTab({ hosts, busy, setBusy, setErr, setMsg, loadHosts }: GitTokenTabProps) {
  const [credHost, setCredHost] = useState('');
  const [credToken, setCredToken] = useState('');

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

  return (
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
  );
}
