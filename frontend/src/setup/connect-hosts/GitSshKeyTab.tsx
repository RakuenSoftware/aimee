import { useState } from 'react';
import { Button } from '@rakuensoftware/smoothgui';
import { apiFetch as api } from '../../api/client';
import { connectHostsInput as input, sectionTitle } from './types';

export interface GitSshKeyTabProps {
  busy: boolean;
  setBusy: (busy: boolean) => void;
  setErr: (err: string) => void;
  setMsg: (msg: string) => void;
}

export default function GitSshKeyTab({ busy, setBusy, setErr, setMsg }: GitSshKeyTabProps) {
  const [sshKey, setSshKey] = useState('');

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
  );
}
