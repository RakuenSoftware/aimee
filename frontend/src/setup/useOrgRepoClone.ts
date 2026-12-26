import { useCallback, useState } from 'react';
import type { OrgRepoEntry } from '../components/OrgRepoPicker';
import { repoAlreadyCloned, type GitProjectsResponse, type OwnerRef, type ProjectDetail } from './ownerUrl';
import { cloneRepos, type CloneProgress, type CloneResult } from './cloneRepos';
import { notifySetupUpdated } from './setupState';
import { apiFetch as api } from '../api/client';

export interface UseOrgRepoCloneOptions {
  projects: string[];
  details: ProjectDetail[];
  refreshProjects: () => Promise<GitProjectsResponse | undefined>;
  onTokenSaved?: () => Promise<void>;
}

/**
 * Shared org-repository enumeration and bulk-clone workflow used by both
 * Projects and ConnectWorkspace.
 */
export function useOrgRepoClone({
  projects,
  details,
  refreshProjects,
  onTokenSaved,
}: UseOrgRepoCloneOptions) {
  const [orgRef, setOrgRef] = useState<OwnerRef | null>(null);
  const [repos, setRepos] = useState<OrgRepoEntry[]>([]);
  const [selected, setSelected] = useState<Record<string, boolean>>({});
  const [provider, setProvider] = useState('');
  const [results, setResults] = useState<CloneResult[]>([]);
  const [progress, setProgress] = useState<CloneProgress | null>(null);
  const [listing, setListing] = useState(false);
  const [cloning, setCloning] = useState(false);

  const listRepos = useCallback(
    async (owner: OwnerRef, token?: string): Promise<string> => {
      setListing(true);
      setResults([]);
      try {
        if (token && token.trim()) {
          await api('/api/git/credentials', {
            method: 'POST',
            body: JSON.stringify({ host: owner.host, token: token.trim() }),
          }).catch(() => undefined);
          await onTokenSaved?.();
        }
        const q = `host=${encodeURIComponent(owner.host)}&owner=${encodeURIComponent(owner.owner)}`;
        const r = await api(`/api/git/org-repos?${q}`, { method: 'GET' });
        const d = await r.json().catch(() => ({}));
        if (!r.ok) {
          setOrgRef(null);
          setRepos([]);
          return String(d.error || `could not list repositories (${r.status})`);
        }
        const list: OrgRepoEntry[] = d.repos || [];
        setOrgRef(owner);
        setRepos(list);
        setProvider(d.provider || '');
        const sel: Record<string, boolean> = {};
        for (const repo of list) {
          sel[repo.name] = !repoAlreadyCloned(repo, owner.owner, projects, details);
        }
        setSelected(sel);
        return list.length === 0 ? 'No repositories found for that owner.' : '';
      } catch {
        setOrgRef(null);
        setRepos([]);
        return 'aimee-server unavailable';
      } finally {
        setListing(false);
      }
    },
    [projects, details, onTokenSaved],
  );

  const cloneSelected = useCallback(
    async (ownerOverride?: OwnerRef | null): Promise<string> => {
      const target = ownerOverride ?? orgRef;
      if (!target) return '';
      const chosen = repos
        .filter((r) => selected[r.name] && !repoAlreadyCloned(r, target.owner, projects, details))
        .map((r) => ({ name: r.name, clone_url: r.clone_url }));
      if (chosen.length === 0) return 'Select at least one repository.';
      setCloning(true);
      setResults([]);
      try {
        const error = await cloneRepos(
          target,
          chosen,
          api,
          (result) => setResults((previous) => [...previous, result]),
          async () => {
            const inventory = await refreshProjects();
            notifySetupUpdated();
            return inventory;
          },
          { onProgress: setProgress },
        );
        return error || '';
      } finally {
        setCloning(false);
      }
    },
    [orgRef, repos, selected, projects, details, refreshProjects],
  );

  const toggleRepo = useCallback((name: string, checked: boolean) => {
    setSelected((prev) => ({ ...prev, [name]: checked }));
  }, []);

  const selectAll = useCallback(
    (ownerName: string) => {
      const sel: Record<string, boolean> = {};
      for (const r of repos) sel[r.name] = !repoAlreadyCloned(r, ownerName, projects, details);
      setSelected(sel);
    },
    [repos, projects, details],
  );

  const selectNone = useCallback(() => {
    setSelected({});
  }, []);

  const reset = useCallback(() => {
    setOrgRef(null);
    setRepos([]);
    setSelected({});
    setProvider('');
    setResults([]);
    setProgress(null);
  }, []);

  return {
    orgRef,
    repos,
    selected,
    provider,
    results,
    progress,
    listing,
    cloning,
    listRepos,
    cloneSelected,
    toggleRepo,
    selectAll,
    selectNone,
    reset,
  };
}
