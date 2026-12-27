import { useEffect, useMemo, useRef, useState, useCallback } from 'react';
import { Panel, Button } from '@rakuensoftware/smoothgui';
import ConnectHosts from '../setup/ConnectHosts';
import OrgRepoPicker from '../components/OrgRepoPicker';
import TitledModal from '../components/TitledModal';
import { useSessions } from '../SessionContext';
import { groupProjectsByOrg, parseOwnerOnly, type GitProjectsResponse, type OwnerRef, type ProjectDetail, type ProjectDeleteResponse } from '../setup/ownerUrl';
import { notifySetupUpdated } from '../setup/setupState';
import { useOrgRepoClone } from '../setup/useOrgRepoClone';
import { fieldInput as input } from '../shared/formStyles';
import { apiFetch as api } from '../api/client';
import { useVisibilityInterval } from '../hooks/useVisibilityInterval';

/* Git projects (webchat-git WP-F2). The page is focused on managing repos: it
 * lists the user's cloned projects, connects new ones, and runs per-project git
 * ops — all via /api/git/* (the server forwards to /v1/workspace/* with the
 * user's webuser: identity; creds live only in the sealed vault). The connect
 * field also accepts an owner/org URL (e.g. github.com/RakuenSoftware): it then
 * enumerates the owner's repositories and bulk-clones the selected ones,
 * mirroring the wizard's Workspaces step.
 *
 * Connecting a git ACCOUNT (OAuth / token / SSH key) is a one-click launch of
 * the shared wizard flow (ConnectHosts) in a modal — the same UI as onboarding,
 * so there is a single source of truth for host auth rather than a duplicate. */

const READ_OPS = ['status', 'log', 'diff', 'branch'] as const;
const REMOTE_OPS = ['fetch', 'pull', 'push'] as const;
// Hover help for each git op button.
const OP_HELP: Record<string, string> = {
  status: 'Show the working-tree status of this project.',
  log: 'Show recent commit history.',
  diff: 'Show uncommitted changes.',
  branch: 'List branches.',
  fetch: 'Fetch updates from the remote.',
  pull: 'Pull and merge remote changes.',
  push: 'Push local commits to the remote.',
};

function projectDetailsEqual(a: ProjectDetail[], b: ProjectDetail[]): boolean {
  if (a.length !== b.length) return false;
  for (let i = 0; i < a.length; i++) {
    if (a[i].ref !== b[i].ref || a[i].org !== b[i].org || a[i].name !== b[i].name || a[i].remote !== b[i].remote) {
      return false;
    }
  }
  return true;
}

export default function Projects() {
  const { active } = useSessions();
  const [projects, setProjects] = useState<string[]>([]);
  const [details, setDetails] = useState<ProjectDetail[]>([]);
  const [selected, setSelected] = useState<string>('');
  const [output, setOutput] = useState<string>('');
  const [busy, setBusy] = useState(false);
  const [err, setErr] = useState<string>('');
  const [url, setUrl] = useState('');
  const [name, setName] = useState('');
  const [token, setToken] = useState('');
  const [commitMsg, setCommitMsg] = useState('');
  const [prTitle, setPrTitle] = useState('');
  const [branch, setBranch] = useState('');
  const [hosts, setHosts] = useState<string[]>([]);
  // The "Connect git account" modal — runs the shared wizard auth flow.
  const [connectOpen, setConnectOpen] = useState(false);
  // Post-clone notices (org placement, kb indexing) for the single-repo form.
  const [cloneNotes, setCloneNotes] = useState<string[]>([]);
  // Delete flow: the ref pending confirmation and the typed-ref gate. The
  // delete is local to this environment — it removes the clone, and never
  // touches aimee-kb — so there is no knowledge-service failure to force past.
  const [delRef, setDelRef] = useState('');
  const [delTyped, setDelTyped] = useState('');
  const [notice, setNotice] = useState('');
  const mountedRef = useRef(true);
  const projectsReqRef = useRef(0);

  useEffect(() => {
    mountedRef.current = true;
    return () => {
      mountedRef.current = false;
      ++projectsReqRef.current;
    };
  }, []);

  const loadHosts = useCallback(async () => {
    try {
      const r = await api('/api/git/credentials', { method: 'GET' });
      const d = await r.json();
      if (mountedRef.current && r.ok) setHosts(d.hosts || []);
    } catch { /* server unavailable — leave list empty */ }
  }, []);

  const loadProjects = useCallback(async (clearError = true) => {
    const reqId = ++projectsReqRef.current;
    if (clearError) setErr('');
    try {
      const r = await api('/api/git/projects', { method: 'GET' });
      const d: GitProjectsResponse = await r.json();
      if (!mountedRef.current || reqId !== projectsReqRef.current) return;
      if (!r.ok) { setErr(d.error || 'failed to list projects'); return; }
      const ps: string[] = d.projects || [];
      const nextDetails = d.details || [];
      setProjects(prev => (prev.length === ps.length && prev.every((v, i) => v === ps[i]) ? prev : ps));
      setDetails(prev => (projectDetailsEqual(prev, nextDetails) ? prev : nextDetails));
      setSelected(s => (s && ps.includes(s) ? s : ps[0] || ''));
      return d;
    } catch {
      if (mountedRef.current && reqId === projectsReqRef.current) setErr('aimee-server unavailable');
    }
  }, []);

  const refreshProjectsSilent = useCallback(() => loadProjects(false), [loadProjects]);
  const org = useOrgRepoClone({
    projects,
    details,
    refreshProjects: refreshProjectsSilent,
    onTokenSaved: loadHosts,
  });
  const anyBusy = busy || org.listing || org.cloning;

  useEffect(() => { loadProjects(); loadHosts(); }, [loadProjects, loadHosts]);
  useVisibilityInterval(() => {
    void loadProjects(false);
  }, connectOpen ? null : 5000, { refreshOnFocus: true });

  const ownerPreview = useMemo(() => parseOwnerOnly(url), [url]);
  const orgGroups = useMemo(() => groupProjectsByOrg(projects, details), [projects, details]);

  async function removeCred(host: string) {
    setBusy(true); setErr('');
    try {
      const r = await api('/api/git/credentials', {
        method: 'DELETE',
        body: JSON.stringify({ host }),
      });
      if (!r.ok) { const d = await r.json(); setErr(d.error || 'could not remove credential'); }
      else { await loadHosts(); }
    } catch {
      setErr('could not remove credential');
    } finally { setBusy(false); }
  }

  async function connect() {
    if (!url.trim()) return;
    // An owner/org URL (no repo segment) enumerates instead of cloning.
    const owner = parseOwnerOnly(url);
    if (owner) { await listOrgRepos(owner); return; }
    setBusy(true); setErr(''); setOutput(''); setCloneNotes([]);
    try {
      const r = await api('/api/git/clone', {
        method: 'POST',
        body: JSON.stringify({ url: url.trim(), name: name.trim() || undefined, token: token.trim() || undefined }),
      });
      const d = await r.json();
      if (!r.ok) { setErr(d.error || 'clone failed'); }
      else {
        setUrl(''); setName(''); setToken('');
        const notes: string[] = [];
        if (d.org_note) notes.push(d.org_note);
        if (d.kb_indexed === false) notes.push(`not indexed in the knowledge base — ${d.kb_reason || 'knowledge service unavailable'}`);
        setCloneNotes(notes);
        await loadHosts(); setSelected(d.name || '');
      }
    } catch {
      setErr('No clone result received. It may still finish on the server. Refresh projects before retrying.');
    } finally {
      await loadProjects(false);
      notifySetupUpdated();
      setBusy(false);
    }
  }

  // Enumerate an owner/org's repositories (wizard parity: /api/git/org-repos).
  async function listOrgRepos(owner: OwnerRef) {
    setErr(''); setOutput(''); setCloneNotes([]);
    const tok = token.trim();
    if (tok) setToken('');
    const error = await org.listRepos(owner, tok);
    if (error) setErr(error);
  }

  async function cloneOrgSelected() {
    setErr('');
    const error = await org.cloneSelected();
    if (error) setErr(error);
    else setUrl('');
  }

  function openDelete(ref: string) {
    setDelRef(ref); setDelTyped(''); setErr(''); setNotice('');
  }

  function closeDelete() {
    setDelRef(''); setDelTyped('');
  }

  async function deleteProject() {
    if (!delRef || delTyped !== delRef) return;
    setBusy(true); setErr(''); setNotice('');
    try {
      const r = await api('/api/git/projects/delete', {
        method: 'POST',
        body: JSON.stringify({ ref: delRef }),
      });
      const d: ProjectDeleteResponse = await r.json().catch(() => ({}));
      if (r.ok) {
        setNotice(`Deleted ${delRef}.`);
        closeDelete();
        await loadProjects();
        notifySetupUpdated();
      } else {
        setErr(d.error || `delete failed (${r.status})`);
      }
    } catch { setErr('aimee-server unavailable'); } finally { setBusy(false); }
  }

  async function runOp(op: string, extra?: Record<string, unknown>): Promise<boolean> {
    if (!selected) return false;
    setBusy(true); setErr(''); setOutput('');
    try {
      // When operating on the active session's project, act on that session's
      // isolated worktree (the same tree its agent edits), not the shared base.
      const session_id = active && active.projectName === selected ? active.aimeeSid : '';
      const r = await api('/api/git/op', {
        method: 'POST',
        body: JSON.stringify({ project: selected, op, session_id, ...extra }),
      });
      const d = await r.json();
      if (!r.ok) { setErr(d.error || `${op} failed`); return false; }
      setOutput(d.output || `(${op}: ok)`);
      return true;
    } catch { return false; } finally { setBusy(false); }
  }

  return (
    <div style={{ padding: '16px', display: 'flex', flexDirection: 'column', gap: '12px', height: '100%', overflow: 'auto' }}>
      <Panel title="Connect a repository">
        <div style={{ padding: '12px', display: 'flex', flexDirection: 'column', gap: '8px' }}>
          <div style={{ display: 'flex', gap: '8px', flexWrap: 'wrap', alignItems: 'center' }}>
            <input style={{ ...input, flex: 2, minWidth: '260px' }}
              placeholder="repo URL — or an owner/org (e.g. github.com/RakuenSoftware) to clone its repos"
              value={url} onChange={e => setUrl(e.target.value)}
              onKeyDown={e => { if (e.key === 'Enter' && url.trim() && !anyBusy) connect(); }} />
            <input style={{ ...input, flex: 1, minWidth: '120px' }} placeholder="name (optional)"
              value={name} onChange={e => setName(e.target.value)} />
            <Button variant="primary" size="sm"
              disabled={anyBusy || !url.trim()} onClick={connect}
              title="Clone the repository, or if you entered an owner/org URL, list its repositories to bulk-clone.">
              {ownerPreview ? 'List repositories' : 'Clone'}
            </Button>
          </div>
          <input style={{ ...input, width: '100%' }} type="password" autoComplete="off"
            placeholder="access token — only for a private repo/org (GitHub/Gitea/GitLab…); saved server-side per host"
            value={token} onChange={e => setToken(e.target.value)} />

          {/* Owner/org enumeration: pick the repos, bulk-clone as projects. */}
          {org.orgRef && (
            <OrgRepoPicker
              heading={`${org.orgRef.host}/${org.orgRef.owner}: ${org.repos.length} repositor${org.repos.length === 1 ? 'y' : 'ies'}${org.provider ? ` · ${org.provider}` : ''}`}
              ownerName={org.orgRef.owner}
              repos={org.repos}
              selected={org.selected}
              onToggleRepo={org.toggleRepo}
              onSelectAll={() => org.selectAll(org.orgRef!.owner)}
              onSelectNone={org.selectNone}
              projects={projects}
              details={details}
              busy={anyBusy}
              buttonSize="sm"
              onCloneSelected={cloneOrgSelected}
              progress={org.progress}
              results={org.results}
            />
          )}
          {cloneNotes.length > 0 && (
            <div style={{ display: 'flex', flexDirection: 'column', gap: '3px' }}>
              {cloneNotes.map(n => <div key={n} style={{ fontSize: '12px', color: 'var(--sg-warning-dark)' }}>{n}</div>)}
            </div>
          )}
        </div>
      </Panel>

      <Panel title="Git accounts" count={hosts.length}>
        <div style={{ padding: '12px', display: 'flex', flexDirection: 'column', gap: '10px' }}>
          <div style={{ display: 'flex', alignItems: 'center', gap: '10px', flexWrap: 'wrap' }}>
            <Button variant="primary" size="sm"
              title="Connect a git account (OAuth, access token, or SSH key) via the setup wizard."
              onClick={() => setConnectOpen(true)}>+ Connect git account</Button>
            <span style={{ color: 'var(--sg-text-faint)', fontSize: '12px' }}>
              OAuth sign-in, an access token, or an SSH key — stored server-side, never shown again.
            </span>
          </div>
          {hosts.length > 0 && (
            <div style={{ display: 'flex', flexDirection: 'column', gap: '4px' }}>
              {hosts.map(h => (
                <div key={h} style={{ display: 'flex', alignItems: 'center', gap: '8px' }}>
                  <span style={{ fontSize: '13px', fontFamily: 'monospace', flex: 1 }}>{h}</span>
                  <span style={{ fontSize: '11px', color: 'var(--sg-success-dark)' }}>● token set</span>
                  <Button variant="danger" size="sm" disabled={busy}
                    title="Delete the stored access token for this git host."
                    onClick={() => removeCred(h)}>remove</Button>
                </div>
              ))}
            </div>
          )}
        </div>
      </Panel>

      <Panel title="Projects" count={projects.length}>
        <div style={{ padding: '12px', display: 'flex', flexDirection: 'column', gap: '10px' }}>
          {projects.length === 0 ? (
            <div style={{ color: 'var(--sg-text-faint)', fontSize: '13px' }}>No projects yet — connect a repository above.</div>
          ) : (
            <div style={{ display: 'flex', flexDirection: 'column', gap: '8px' }}>
              {orgGroups.map(g => (
                <div key={g.org || '(ungrouped)'} style={{ display: 'flex', flexDirection: 'column', gap: '4px' }}>
                  <div style={{ fontSize: '11px', fontWeight: 700, color: 'var(--sg-text-faint)', textTransform: 'uppercase', letterSpacing: '0.5px' }}>
                    {g.org || 'ungrouped'}
                  </div>
                  <div style={{ display: 'flex', gap: '6px', flexWrap: 'wrap' }}>
                    {g.refs.map(p => (
                      <span key={p} style={{ display: 'inline-flex' }}>
                        <Button onClick={() => { setSelected(p); setOutput(''); setErr(''); }}
                          variant={p === selected ? 'primary' : 'default'} size="sm"
                          title="Select this project to run git operations on it."
                          style={{ borderRadius: '4px 0 0 4px' }}>
                          {p}
                        </Button>
                        <Button variant="danger" size="sm" title={`Delete ${p}`} disabled={busy} onClick={() => openDelete(p)}
                          style={{ borderRadius: '0 4px 4px 0', borderLeft: 'none' }}>
                          ×
                        </Button>
                      </span>
                    ))}
                  </div>
                </div>
              ))}
            </div>
          )}

          {delRef && (
            <div style={{ border: '1px solid var(--sg-danger)', borderRadius: '6px', padding: '10px', background: 'var(--sg-danger-bg)',
                          display: 'flex', flexDirection: 'column', gap: '8px' }}>
              <div style={{ fontSize: '13px', fontWeight: 600, color: 'var(--sg-danger)' }}>Delete {delRef}?</div>
              <div style={{ fontSize: '12px', color: 'var(--sg-danger-dark)' }}>
                This removes the clone from this server. Type{' '}
                <code style={{ background: 'var(--sg-danger-bg)', padding: '1px 5px', borderRadius: '4px' }}>{delRef}</code> to confirm.
              </div>
              <div style={{ display: 'flex', gap: '8px', flexWrap: 'wrap', alignItems: 'center' }}>
                <input style={{ ...input, flex: 1, minWidth: '180px', fontFamily: 'monospace' }} placeholder={delRef}
                  value={delTyped} onChange={e => setDelTyped(e.target.value)} />
                <Button variant="danger" size="sm"
                  disabled={busy || delTyped !== delRef} onClick={() => deleteProject()}
                  title="Permanently delete this project's clone from this server.">Delete</Button>
                <Button size="sm" disabled={busy} onClick={closeDelete}>Cancel</Button>
              </div>
            </div>
          )}

          {selected && (
            <div style={{ display: 'flex', flexDirection: 'column', gap: '8px' }}>
              <div style={{ display: 'flex', gap: '6px', flexWrap: 'wrap', alignItems: 'center' }}>
                {READ_OPS.map(op => (
                  <Button key={op} size="sm" disabled={busy} title={OP_HELP[op]} onClick={() => runOp(op)}>{op}</Button>
                ))}
                {REMOTE_OPS.map(op => (
                  <Button key={op} size="sm" style={{ borderColor: 'var(--sg-warning-dark)' }} disabled={busy} title={OP_HELP[op]} onClick={() => runOp(op)}>{op}</Button>
                ))}
              </div>
              <div style={{ display: 'flex', gap: '6px', flexWrap: 'wrap', alignItems: 'center' }}>
                <input style={{ ...input, flex: 1, minWidth: '180px' }} placeholder="commit message"
                  value={commitMsg} onChange={e => setCommitMsg(e.target.value)} />
                <Button size="sm" disabled={busy || !commitMsg.trim()}
                  title="Commit staged changes with the entered message."
                  onClick={() => { runOp('commit', { message: commitMsg }); setCommitMsg(''); }}>commit</Button>
                <input style={{ ...input, width: '140px' }} placeholder="branch"
                  value={branch} onChange={e => setBranch(e.target.value)} />
                <Button size="sm" disabled={busy || !branch.trim()}
                  title="Switch to (or create) the named branch."
                  onClick={() => runOp('checkout', { branch })}>checkout</Button>
              </div>
              <div style={{ display: 'flex', gap: '6px', flexWrap: 'wrap', alignItems: 'center' }}>
                <input style={{ ...input, flex: 1, minWidth: '180px' }}
                  placeholder="PR title (optional — empty fills from commits)"
                  value={prTitle} onChange={e => setPrTitle(e.target.value)} />
                <Button size="sm" style={{ borderColor: 'var(--sg-success)' }} disabled={busy}
                  title="Open a GitHub pull request for the pushed branch"
                  onClick={async () => { if (await runOp('pr', { message: prTitle })) setPrTitle(''); }}>open PR</Button>
              </div>
            </div>
          )}

          {err && <div style={{ color: 'var(--sg-danger-dark)', fontSize: '12px' }}>{err}</div>}
          {notice && <div style={{ color: 'var(--sg-success-dark)', fontSize: '12px' }}>{notice}</div>}
          {output && (
            <pre style={{ fontSize: '12px', background: 'var(--sg-dark-surface)', color: 'var(--sg-border-medium)', padding: '10px',
                          borderRadius: '6px', overflow: 'auto', maxHeight: '320px', whiteSpace: 'pre-wrap' }}>
              {output}
            </pre>
          )}
          {anyBusy && <div style={{ color: 'var(--sg-text-faint)', fontSize: '12px' }}>working…</div>}
        </div>
      </Panel>

      {/* Connect a git account: the shared wizard auth flow, one click away. */}
      <TitledModal open={connectOpen} title="Connect a git account" onClose={() => setConnectOpen(false)} size="md">
        <ConnectHosts
          doneLabel="Done"
          onDone={() => setConnectOpen(false)}
          onHostsChanged={() => { loadHosts(); }}
        />
      </TitledModal>
    </div>
  );
}
