import { useEffect, useMemo, useRef, useState } from 'react';
import './app.css';
import { Routes, Route, Navigate, NavLink, useLocation, useNavigate } from 'react-router-dom';
import { Toast, ThemeToggle } from '@rakuensoftware/smoothgui';
import Chat from './pages/Chat';
import Dashboard from './pages/Dashboard';
import Logs from './pages/Logs';
import EditWorkflows from './pages/EditWorkflows';
import WorkflowActions from './pages/WorkflowActions';
import Providers from './pages/Providers';
import Models from './pages/Models';
import Personas from './pages/Personas';
import Roles from './pages/Roles';
import Roundtable from './pages/Roundtable';
import Settings from './pages/Settings';
import Projects from './pages/Projects';
import Graph from './pages/Graph';
import Editor from './pages/Editor';
import Memory from './pages/Memory';
import { SessionProvider, useSessions } from './SessionContext';
import TabTutorial from './components/TabTutorial';
import SetupChip from './components/SetupChip';
import HealthBanner from './components/HealthBanner';
import SetupWizard from './components/SetupWizard';
import ErrorBoundary from './components/PageErrorBoundary';
// Silent-by-default error boundary for optional chrome (setup chip, tab
// tutorial, setup wizard): renders NOTHING on error so a broken overlay is
// dropped instead of unmounting the shell. Shared smoothgui ErrorBoundary,
// aliased to keep the local call-site name and make the silent contract explicit.
import { ErrorBoundary as SilentBoundary } from '@rakuensoftware/smoothgui';
import { OPEN_WIZARD_EVENT } from './setup/setupState';
import { NAV_ITEMS, embeddedNavItems } from './nav';
import { getCsrf } from './api/client';

interface DeploymentProfile {
  profile: 'full' | 'embedded';
  embedded: boolean;
  base_path: string;
  landing_path: string;
  disabled_features: string[];
  upstream_mode: 'standalone' | 'full_fat';
  upstream_url: string;
  upstream_proxied?: boolean;
  auth_mode?: 'pam' | 'oidc' | 'trusted_proxy';
  trusted_proxy?: boolean;
}

// Page-level ErrorBoundary lives in ./components/PageErrorBoundary.tsx.

/* Top bar: one tab per session. A session bundles a chat + the project it runs
 * in; every tool operates on the active session's project. */
function SessionTabBar() {
  const { sessions, activeId, addSession, closeSession, selectSession, renameSession } = useSessions();
  const navigate = useNavigate();
  const [editing, setEditing] = useState<string>('');
  const editRef = useRef<HTMLInputElement>(null);

  useEffect(() => { if (editing) editRef.current?.focus(); }, [editing]);

  return (
    <div role="tablist" aria-label="Chat sessions" style={{ display: 'flex', alignItems: 'center', gap: 4, flex: 1, overflowX: 'auto' }}>
      {sessions.map(s => {
        const isActive = s.id === activeId;
        return (
          <div
            key={s.id}
            role="tab"
            aria-selected={isActive}
            tabIndex={0}
            onClick={() => { selectSession(s.id); navigate('/chat'); }}
            onKeyDown={e => { if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); selectSession(s.id); navigate('/chat'); } }}
            onDoubleClick={() => setEditing(s.id)}
            title={s.projectName ? `${s.name} · ${s.projectName}` : s.name}
            style={{
              display: 'flex', alignItems: 'center', gap: 6, padding: '4px 8px', borderRadius: 6,
              cursor: 'pointer', fontSize: 13, whiteSpace: 'nowrap', maxWidth: 220,
              background: isActive ? 'var(--sg-dark-surface-alt)' : 'transparent',
              color: isActive ? 'var(--sg-sidebar-text)' : 'var(--sg-text-faint)', border: '1px solid', borderColor: isActive ? 'var(--sg-dark-surface-alt)' : 'transparent',
            }}
          >
            {editing === s.id ? (
              <input
                ref={editRef}
                defaultValue={s.name}
                onClick={e => e.stopPropagation()}
                onBlur={e => { renameSession(s.id, e.target.value); setEditing(''); }}
                onKeyDown={e => {
                  if (e.key === 'Enter') { renameSession(s.id, (e.target as HTMLInputElement).value); setEditing(''); }
                  if (e.key === 'Escape') setEditing('');
                }}
                style={{ width: 110, background: 'var(--sg-dark-surface)', color: 'var(--sg-sidebar-text)', border: '1px solid var(--sg-dark-surface-alt)', borderRadius: 4, fontSize: 13, padding: '1px 4px' }}
              />
            ) : (
              <span style={{ overflow: 'hidden', textOverflow: 'ellipsis' }}>
                {s.name}{s.projectName ? <span style={{ color: 'var(--sg-text-secondary)', marginLeft: 5 }}>· {s.projectName}</span> : null}
              </span>
            )}
            <button
              type="button"
              aria-label={`Close ${s.name}`}
              onClick={e => { e.stopPropagation(); closeSession(s.id); }}
              title="Close session"
              style={{ background: 'none', border: 'none', cursor: 'pointer', color: 'var(--sg-text-secondary)', fontSize: 14, lineHeight: 1, padding: '0 2px' }}
              onMouseOver={e => (e.currentTarget.style.color = 'var(--sg-danger)')}
              onMouseOut={e => (e.currentTarget.style.color = 'var(--sg-text-secondary)')}
            >×</button>
          </div>
        );
      })}
      <button
        type="button"
        aria-label="New session"
        onClick={() => { addSession(); navigate('/chat'); }}
        title="New session"
        style={{ background: 'transparent', color: 'var(--sg-primary)', border: '1px dashed var(--sg-dark-surface-alt)', borderRadius: 6, cursor: 'pointer', fontSize: 16, lineHeight: 1, padding: '3px 9px' }}
      >+</button>
    </div>
  );
}

function LogoutButton({ basePath = '' }: { basePath?: string }) {

  function handleLogout(e: React.MouseEvent) {
    e.preventDefault();
    localStorage.removeItem('aimee_chat_tabs');
    localStorage.removeItem('aimee_active_chat_tab');
    localStorage.removeItem('aimee_sessions');
    localStorage.removeItem('aimee_active_session');
    localStorage.removeItem('aimee_server_sessions_authoritative_v1');
    localStorage.removeItem('aimee_sessions_owner');
    localStorage.removeItem('aimee_proposal_draft');
    fetch('/logout', {
      method: 'POST',
      headers: { 'X-CSRF-Token': getCsrf() },
    }).finally(() => {
      window.location.href = `${basePath}/login`;
    });
  }

  return (
    <a
      href={`${basePath}/logout`}
      onClick={handleLogout}
      style={{ color: 'var(--sg-text-secondary)', fontSize: '13px', textDecoration: 'none' }}
      onMouseOver={e => (e.currentTarget.style.color = 'var(--sg-text)')}
      onMouseOut={e => (e.currentTarget.style.color = 'var(--sg-text-secondary)')}
    >
      Logout
    </a>
  );
}

export default function App({ basePath = '' }: { basePath?: string }) {
  const [ready, setReady] = useState(false);
  const [wizardOpen, setWizardOpen] = useState(false);
  const [currentUser, setCurrentUser] = useState<string>('');
  const [deployment, setDeployment] = useState<DeploymentProfile>({
    profile: 'full',
    embedded: false,
    base_path: basePath,
    landing_path: `${basePath}/chat`,
    disabled_features: [],
    upstream_mode: 'standalone',
    upstream_url: '',
    auth_mode: 'pam',
    trusted_proxy: false,
  });
  const location = useLocation();
  const inHostFrame = useMemo(() => {
    try {
      const qs = new URLSearchParams(window.location.search);
      return qs.get('chrome') === 'embedded' || window.self !== window.top;
    } catch {
      return true;
    }
  }, []);

  const isEmbedded = deployment.embedded || deployment.profile === 'embedded';

  // The setup chip / "Re-run setup" dispatch this event to open the wizard.
  useEffect(() => {
    if (isEmbedded) {
      setWizardOpen(false);
      return;
    }
    const openWizard = () => setWizardOpen(true);
    window.addEventListener(OPEN_WIZARD_EVENT, openWizard);
    return () => window.removeEventListener(OPEN_WIZARD_EVENT, openWizard);
  }, [isEmbedded]);

  useEffect(() => {
    const controller = new AbortController();
    const { signal } = controller;
    const loginUrl = `${basePath}/login`;
    Promise.all([
      fetch('/api/chat/session', { signal }).then(r => {
        if (r.status === 401) {
          window.location.href = loginUrl;
          return null;
        }
        return r.json();
      }),
      fetch('/api/deployment/profile', { signal })
        .then(r => (r.ok ? r.json() : null))
        .catch(() => null),
      fetch('/api/auth/me', { signal })
        .then(r => (r.ok ? r.json() : null))
        .catch(() => null),
    ])
      .then(([sessionData, profileData, meData]: [{ csrf?: string } | null, DeploymentProfile | null, { username?: string } | null]) => {
        if (signal.aborted || sessionData === null) return;
        if (sessionData.csrf) window._csrf = sessionData.csrf;
        if (profileData && (profileData.profile === 'embedded' || profileData.profile === 'full')) {
          setDeployment(profileData);
        }
        if (meData?.username) {
          setCurrentUser(meData.username);
        }
        setReady(true);
      })
      .catch(() => {
        if (!signal.aborted) window.location.href = loginUrl;
      });
    return () => controller.abort();
  }, [basePath]);

  const isTrustedProxy = deployment.trusted_proxy === true || deployment.auth_mode === 'trusted_proxy';
  const navItems = isEmbedded ? embeddedNavItems() : NAV_ITEMS;
  const hideOuterHeader = isEmbedded && inHostFrame;

  if (!ready) {
    return (
      <div style={{ display: 'flex', alignItems: 'center', justifyContent: 'center', height: '100vh', color: 'var(--sg-text-faint)', fontFamily: 'var(--sg-font-sans)' }}>
        Loading…
      </div>
    );
  }

  return (
    <SessionProvider initialUsername={currentUser || undefined} enabled={!isEmbedded}>
      <div className="aimee-shell" style={{ display: 'flex', flexDirection: 'column', height: '100vh' }}>
        {/* Top bar: brand + session tabs + logout. Runtime options live on the
            Settings page and the tabs that own them — there is no gear menu. */}
        {!hideOuterHeader && (
          <header
            style={{
              display: 'flex', alignItems: 'center', height: '46px', flexShrink: 0, gap: 14,
              background: 'var(--sg-dark-surface)', borderBottom: '1px solid var(--sg-dark-border)', padding: '0 14px',
            }}
          >
            <span style={{ color: 'var(--sg-primary)', fontWeight: 700, fontSize: 18 }}>
              {isEmbedded ? 'aimee embedded' : 'aimee'}
            </span>
            {!isEmbedded && <SessionTabBar />}
            {isEmbedded && <div style={{ flex: 1 }} />}
            {!isEmbedded && <SilentBoundary><SetupChip /></SilentBoundary>}
            {/* Follows the OS until clicked; the first click pins an explicit
                choice and persists it (smoothgui owns that logic and the storage
                key the pre-paint script in index.html reads). */}
            <SilentBoundary><ThemeToggle /></SilentBoundary>
            {isTrustedProxy ? (
              currentUser ? (
                <span style={{ color: 'var(--sg-text-secondary)', fontSize: '12px' }} title="Authenticated via host reverse proxy">
                  {currentUser}
                </span>
              ) : null
            ) : (
              <LogoutButton basePath={basePath} />
            )}
          </header>
        )}
        <SilentBoundary><HealthBanner /></SilentBoundary>
        {/* Body: vertical tool nav (left) + content. */}
        <div className="aimee-body" style={{ display: 'flex', flex: 1, minHeight: 0 }}>
          <nav
            className="aimee-navigation" aria-label="Workspace tools"
            style={{
              display: 'flex', flexDirection: 'column', gap: 2, width: 132, flexShrink: 0,
              background: 'var(--sg-dark-surface)', borderRight: '1px solid var(--sg-dark-border)', padding: '8px 6px',
            }}
          >
            {navItems.map(it => (
              <NavLink
                key={it.route}
                to={it.route}
                title={it.hint}
                style={({ isActive }) => ({
                  display: 'flex', alignItems: 'center', gap: 8, padding: '8px 10px', borderRadius: 6,
                  fontSize: 14, textDecoration: 'none',
                  color: isActive ? 'var(--sg-sidebar-text)' : 'var(--sg-text-faint)',
                  background: isActive ? 'var(--sg-dark-surface-alt)' : 'transparent',
                  fontWeight: isActive ? 600 : 400,
                })}
              >
                <span aria-hidden style={{ fontSize: 16 }}>{it.icon}</span> {it.label}
              </NavLink>
            ))}
            {isEmbedded && (
              <div
                style={{
                  marginTop: 'auto', padding: '8px 8px 4px', borderTop: '1px solid var(--sg-dark-border)',
                  fontSize: 11, color: 'var(--sg-text-faint)', lineHeight: 1.4,
                }}
              >
                <div>Profile: <strong>embedded</strong></div>
                <div>
                  Upstream:{' '}
                  <strong>
                    {deployment.upstream_mode === 'full_fat'
                      ? `${deployment.upstream_url}${deployment.upstream_proxied ? ' (mTLS)' : ' (local fallback)'}`
                      : 'standalone'}
                  </strong>
                </div>
              </div>
            )}
          </nav>
          {/* Content: flex:1 + minHeight:0 so pages using height:100% resolve.
           * position:relative anchors the per-tab tutorial overlay/"?" button. */}
          <main style={{ position: 'relative', flex: 1, minWidth: 0, minHeight: 0, overflow: 'auto', background: 'var(--sg-surface)' }}>
            {!wizardOpen && (
              <SilentBoundary><TabTutorial route={location.pathname} /></SilentBoundary>
            )}
            <ErrorBoundary key={location.pathname}>
              <Routes>
                <Route path="/chat" element={isEmbedded ? <Navigate to="/dashboard" replace /> : <Chat />} />
                <Route path="/dashboard" element={<Dashboard />} />
                <Route path="/logs" element={<Logs />} />
                <Route path="/edit-workflows" element={isEmbedded ? <Navigate to="/dashboard" replace /> : <EditWorkflows />} />
                <Route path="/workflow-actions" element={isEmbedded ? <Navigate to="/dashboard" replace /> : <WorkflowActions />} />
                <Route path="/providers" element={<Providers />} />
                <Route path="/models" element={<Models />} />
                {/* Pre-rename routes: the roster tab was "Agents" (and "delegates"
                    before that). Keep both redirecting so bookmarks survive. */}
                <Route path="/agents" element={<Navigate to="/models" replace />} />
                <Route path="/delegates" element={<Navigate to="/models" replace />} />
                <Route path="/personas" element={<Personas />} />
                <Route path="/roles" element={<Roles />} />
                <Route path="/roundtable" element={isEmbedded ? <Navigate to="/dashboard" replace /> : <Roundtable />} />
                <Route path="/projects" element={isEmbedded ? <Navigate to="/dashboard" replace /> : <Projects />} />
                <Route path="/graph" element={isEmbedded ? <Navigate to="/dashboard" replace /> : <Graph />} />
                <Route path="/editor" element={isEmbedded ? <Navigate to="/dashboard" replace /> : <Editor />} />
                <Route path="/memory" element={<Memory />} />
                <Route path="/settings" element={<Settings isEmbedded={isEmbedded} />} />
                <Route path="*" element={<Navigate to={isEmbedded ? '/dashboard' : '/chat'} replace />} />
              </Routes>
            </ErrorBoundary>
          </main>
        </div>
      </div>
      {wizardOpen && !isEmbedded && (
        <SilentBoundary><SetupWizard open={wizardOpen} onClose={() => setWizardOpen(false)} /></SilentBoundary>
      )}
      <Toast />
    </SessionProvider>
  );
}
