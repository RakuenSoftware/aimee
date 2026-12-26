import { useCallback, useEffect, useRef, useState } from 'react';
import { Button } from '@rakuensoftware/smoothgui';
import OrgRepoPicker from '../components/OrgRepoPicker';
import { parseOwner, type GitProjectsResponse, type ProjectDetail } from './ownerUrl';
import { useOrgRepoClone } from './useOrgRepoClone';
import { apiFetch as api } from '../api/client';
import { useVisibilityInterval } from '../hooks/useVisibilityInterval';

/* Wizard — Workspaces & projects. A workspace is your collection of projects: the
 * repos under an owner/org (e.g. github.com/RakuenSoftware). Point at that owner,
 * list its repositories, pick the ones you want, and bulk-clone them into your
 * workspace. Provider-agnostic (GitHub, GitLab, Gitea/Forgejo, Bitbucket) via the
 * server's host descriptor table.
 *
 * All calls go through the existing /api/git/* proxy:
 *   GET  /api/git/org-repos?host=&owner=   → { provider, repos:[{name,clone_url,…}] }
 *   POST /api/git/clone-org {host,owner,repos:[{name,clone_url}]} → { results:[…] }
 *   POST /api/git/credentials {host,token} (optional, for a private/self-hosted org)
 *   GET  /api/git/projects → already-cloned projects (so re-runs are clear). */

export interface ConnectWorkspaceProps {
  /** Continue to the wizard summary. */
  onDone: () => void;
  /** Keep setup readiness synchronized with the actual cloned inventory. */
  onProjectsChanged?: (count: number) => void;
}

export default function ConnectWorkspace({ onDone, onProjectsChanged }: ConnectWorkspaceProps) {
  const [ownerInput, setOwnerInput] = useState('');
  const [token, setToken] = useState('');
  const [projects, setProjects] = useState<string[]>([]);
  const [details, setDetails] = useState<ProjectDetail[]>([]);
  const [err, setErr] = useState('');
  const [projectsError, setProjectsError] = useState('');
  const mountedRef = useRef(true);
  const projectsReqRef = useRef(0);

  useEffect(() => {
    mountedRef.current = true;
    return () => {
      mountedRef.current = false;
      ++projectsReqRef.current;
    };
  }, []);

  const loadProjects = useCallback(async () => {
    const reqId = ++projectsReqRef.current;
    try {
      const r = await api('/api/git/projects', { method: 'GET' });
      const d: GitProjectsResponse = await r.json();
      if (!mountedRef.current || reqId !== projectsReqRef.current) return;
      if (r.ok) {
        setProjectsError('');
        setProjects(d.projects || []);
        setDetails(d.details || []);
        onProjectsChanged?.((d.projects || []).length);
        return d;
      } else {
        setProjectsError(d.error || 'Could not refresh projects.');
      }
    } catch {
      if (mountedRef.current && reqId === projectsReqRef.current) {
        setProjectsError('Could not refresh projects. The last loaded list is shown.');
      }
    }
  }, [onProjectsChanged]);

  const org = useOrgRepoClone({
    projects,
    details,
    refreshProjects: loadProjects,
  });

  useVisibilityInterval(() => {
    void loadProjects();
  }, 5000, { immediate: true, refreshOnFocus: true });

  async function listRepos() {
    const parsed = parseOwner(ownerInput);
    if (!parsed) {
      setErr('Enter an owner like github.com/RakuenSoftware');
      return;
    }
    setErr('');
    const tok = token.trim();
    if (tok) setToken('');
    const error = await org.listRepos(parsed, tok);
    if (error) setErr(error);
  }

  async function cloneSelected() {
    const parsed = parseOwner(ownerInput);
    if (!parsed) return;
    setErr('');
    const error = await org.cloneSelected(parsed);
    if (error) setErr(error);
  }

  const ownerName = parseOwner(ownerInput)?.owner || '';

  return (
    <div style={{ display: 'grid', gap: 14, marginBottom: 8 }}>
      <div style={{ fontSize: 12.5, color: 'var(--sg-text-muted)', lineHeight: 1.5 }}>
        A <b>workspace</b> is your collection of projects — the repositories under an owner or org.
        Point at one, pick the repos, and clone them in.
      </div>

      <section style={{ display: 'grid', gap: 8 }}>
        <div style={{ display: 'flex', gap: 8, flexWrap: 'wrap', alignItems: 'center' }}>
          <input style={{ ...input, flex: 2, minWidth: 240 }}
            placeholder="owner URL (e.g. github.com/RakuenSoftware)"
            disabled={org.cloning} value={ownerInput} onChange={(e) => setOwnerInput(e.target.value)}
            onKeyDown={(e) => { if (e.key === 'Enter' && ownerInput.trim() && !org.listing) listRepos(); }} />
          <Button variant="primary" disabled={org.cloning || org.listing || !ownerInput.trim()} onClick={listRepos}>
            {org.listing ? 'Listing…' : 'List repositories'}
          </Button>
        </div>
        <input style={{ ...input, width: '100%' }} type="password" autoComplete="off"
          placeholder="access token — only for a private/self-hosted org; saved server-side per host"
          value={token} onChange={(e) => setToken(e.target.value)} />
      </section>

      <OrgRepoPicker
        heading={`${org.repos.length} repositor${org.repos.length === 1 ? 'y' : 'ies'}${org.provider ? ` · ${org.provider}` : ''}`}
        ownerName={ownerName}
        repos={org.repos}
        selected={org.selected}
        onToggleRepo={org.toggleRepo}
        onSelectAll={() => org.selectAll(ownerName)}
        onSelectNone={org.selectNone}
        projects={projects}
        details={details}
        busy={org.cloning}
        cloningLabel="Cloning…"
        onCloneSelected={cloneSelected}
        progress={org.progress}
        results={org.results}
        showResultsHeading
      />

      {projects.length > 0 && (
        <div style={{ fontSize: 12, color: 'var(--sg-text-secondary)' }}>
          Workspace has {projects.length} project{projects.length > 1 ? 's' : ''}: {projects.join(', ')}
        </div>
      )}

      {err && <div style={{ fontSize: 12.5, color: 'var(--sg-danger-dark)' }}>{err}</div>}
      {projectsError && <div style={{ fontSize: 12.5, color: 'var(--sg-danger-dark)' }}>{projectsError}</div>}

      <div>
        <Button onClick={() => { void loadProjects(); }}>Refresh projects</Button>
        <Button variant="primary" disabled={org.cloning} onClick={onDone}>
          {projects.length > 0 ? 'Done' : 'Continue'}
        </Button>
      </div>
    </div>
  );
}

const input: React.CSSProperties = {
  boxSizing: 'border-box', padding: '7px 9px', borderRadius: 6,
  border: '1px solid var(--sg-border-medium)', fontSize: 13, fontFamily: 'ui-monospace, monospace',
};
