import { Button } from '@rakuensoftware/smoothgui';
import { repoAlreadyCloned, type CloneKbAnnotations, type ProjectDetail } from '../setup/ownerUrl';
import type { CloneProgress } from '../setup/cloneRepos';

export interface OrgRepoEntry {
  name: string;
  clone_url: string;
  ssh_url?: string;
  private?: boolean;
}

export interface OrgRepoCloneResult extends CloneKbAnnotations {
  name: string;
  ok: boolean;
  error?: string | null;
}

export interface OrgRepoPickerProps {
  heading: string;
  ownerName: string;
  repos: OrgRepoEntry[];
  selected: Record<string, boolean>;
  onToggleRepo: (name: string, checked: boolean) => void;
  onSelectAll: () => void;
  onSelectNone: () => void;
  projects: string[];
  details: ProjectDetail[];
  busy: boolean;
  cloningLabel?: string;
  buttonSize?: 'sm' | 'md';
  onCloneSelected: () => void;
  progress: CloneProgress | null;
  results: OrgRepoCloneResult[];
  showResultsHeading?: boolean;
}

export default function OrgRepoPicker({
  heading,
  ownerName,
  repos,
  selected,
  onToggleRepo,
  onSelectAll,
  onSelectNone,
  projects,
  details,
  busy,
  cloningLabel,
  buttonSize,
  onCloneSelected,
  progress,
  results,
  showResultsHeading = false,
}: OrgRepoPickerProps) {
  const selectedCount = repos.filter(
    (r) => selected[r.name] && !repoAlreadyCloned(r, ownerName, projects, details),
  ).length;

  return (
    <>
      {repos.length > 0 && (
        <section style={{ display: 'flex', flexDirection: 'column', gap: 6 }}>
          <div style={{ display: 'flex', alignItems: 'center', gap: 10 }}>
            <div style={{ fontSize: 12.5, fontWeight: 700 }}>{heading}</div>
            <button
              type="button"
              style={linkBtn}
              title="Select every repository that is not already cloned."
              onClick={onSelectAll}
            >
              all
            </button>
            <button
              type="button"
              style={linkBtn}
              title="Deselect all repositories."
              onClick={onSelectNone}
            >
              none
            </button>
          </div>
          <div
            style={{
              display: 'flex',
              flexDirection: 'column',
              gap: 2,
              maxHeight: 220,
              overflow: 'auto',
              border: '1px solid var(--sg-border-medium)',
              borderRadius: 6,
              padding: 8,
            }}
          >
            {repos.map((repo) => {
              const already = repoAlreadyCloned(repo, ownerName, projects, details);
              return (
                <label
                  key={repo.name}
                  style={{
                    display: 'flex',
                    alignItems: 'center',
                    gap: 8,
                    fontSize: 13,
                    cursor: already ? 'default' : 'pointer',
                  }}
                >
                  <input
                    type="checkbox"
                    disabled={already}
                    checked={!already && !!selected[repo.name]}
                    onChange={(e) => onToggleRepo(repo.name, e.target.checked)}
                  />
                  <span style={{ fontFamily: 'monospace', flex: 1, color: already ? 'var(--sg-text-hint)' : undefined }}>
                    {repo.name}
                  </span>
                  {repo.private && (
                    <span
                      style={{
                        fontSize: 10.5,
                        color: 'var(--sg-warning-dark)',
                        background: 'var(--sg-warning-bg)',
                        border: '1px solid var(--sg-warning-border)',
                        borderRadius: 4,
                        padding: '0 5px',
                      }}
                    >
                      private
                    </span>
                  )}
                  {already && <span style={{ fontSize: 11, color: 'var(--sg-success-dark)' }}>cloned</span>}
                </label>
              );
            })}
          </div>
          <div>
            <Button
              variant="primary"
              size={buttonSize}
              disabled={busy || selectedCount === 0}
              title="Clone the checked repositories as new projects."
              onClick={onCloneSelected}
            >
              {busy && cloningLabel ? cloningLabel : `Clone selected (${selectedCount})`}
            </Button>
          </div>
        </section>
      )}

      {progress && (
        <div role="status" aria-live="polite">
          {progress.phase === 'checking' ? 'Checking completed clone' : 'Cloning'} {progress.name}{' '}
          ({progress.current} of {progress.total})
        </div>
      )}

      {results.length > 0 && (
        <section style={{ display: 'flex', flexDirection: 'column', gap: 3 }}>
          {showResultsHeading && <div style={{ fontSize: 12.5, fontWeight: 700 }}>Clone results</div>}
          {results.map((res) => (
            <div key={res.name} style={{ display: 'flex', alignItems: 'center', gap: 8, fontSize: 12.5 }}>
              <span aria-hidden>{res.ok ? '✅' : '⛔'}</span>
              <span style={{ fontFamily: 'monospace', flex: 1 }}>{res.name}</span>
              {res.ok && res.org_note && (
                <span style={{ fontSize: 11, color: 'var(--sg-warning-dark)' }}>{res.org_note}</span>
              )}
              {res.ok && res.kb_indexed === false && (
                <span style={{ fontSize: 11, color: 'var(--sg-warning-dark)' }}>
                  not indexed — {res.kb_reason || 'knowledge service unavailable'}
                </span>
              )}
              {!res.ok && <span style={{ color: 'var(--sg-danger-dark)' }}>{res.error || 'failed'}</span>}
            </div>
          ))}
        </section>
      )}
    </>
  );
}

const linkBtn: React.CSSProperties = {
  background: 'none',
  border: 'none',
  color: 'var(--sg-info)',
  cursor: 'pointer',
  fontSize: 12,
  padding: 0,
};
