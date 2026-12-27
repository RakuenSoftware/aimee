import type { CSSProperties, ReactNode } from 'react';
import { fieldInputMonoFull } from '../../shared/formStyles';

export type OAuthProvider = 'github' | 'gitlab' | 'gitea';
export type AuthMethod = 'oauth' | 'token' | 'ssh';

export const METHODS: { id: AuthMethod; label: string; hint: string }[] = [
  { id: 'oauth', label: 'OAuth sign-in', hint: 'Sign in to GitHub, GitLab, or Gitea/Forgejo.' },
  { id: 'token', label: 'Access token', hint: 'An HTTPS access token for any host (incl. Bitbucket).' },
  { id: 'ssh', label: 'SSH key', hint: 'A private key for git over SSH (git@host:owner/repo.git).' },
];

export interface ProviderMeta {
  label: string;
  needsHost: boolean;
  defaultHost: string;
  appHelp: ReactNode;
}

export const PROVIDERS: Record<OAuthProvider, ProviderMeta> = {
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

export interface PendingOAuth {
  code: string;
  uri: string;
  provider: OAuthProvider;
  host: string;
}

export const sectionTitle: CSSProperties = { fontSize: 14, fontWeight: 700, color: 'var(--sg-text)' };
export const connectHostsInput: CSSProperties = { ...fieldInputMonoFull, width: undefined };
