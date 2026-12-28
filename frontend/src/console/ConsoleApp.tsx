import { useEffect, useState } from 'react';
import { Routes, Route, Navigate, NavLink, useLocation } from 'react-router-dom';
import PageErrorBoundary from '../components/PageErrorBoundary';
import { loadSession, login, logout, setUnauthorizedHandler, type SessionInfo } from './api';
import ConsoleDashboard from './pages/ConsoleDashboard';
import Accounts from './pages/Accounts';
import Governance from './pages/Governance';
import Fleet from './pages/Fleet';
import Pipeline from './pages/Pipeline';
import Settings from './pages/Settings';
import TypedFacts from './pages/TypedFacts';
import Memories from './pages/Memories';
import NativeMemory from './pages/NativeMemory';

// ConsoleApp is the shell for the aimee-kb web console: a session gate wrapping a
// nav + the Dashboard / Accounts / Governance / Pipeline / Typed facts / Settings
// surfaces. S0 ships the
// shell and the session/login flow; the pages are filled in S1 (dashboard), S3
// (accounts), and S5 (governance). Pipeline and Settings live here rather than in
// the aimee webchat GUI because the kb owns what they configure — the curator, the
// typed-fact layer, and the embedder/synth tiers.
export default function ConsoleApp() {
  const location = useLocation();
  const [session, setSession] = useState<SessionInfo | null | undefined>(undefined);
  const [fleetMutationBlocked, setFleetMutationBlocked] = useState(false);

  useEffect(() => {
    setUnauthorizedHandler(() => setSession(null));
    return () => setUnauthorizedHandler(null);
  }, []);

  useEffect(() => {
    let alive = true;
    loadSession().then((loaded) => {
      if (!alive) return;
      setSession(loaded);
      setFleetMutationBlocked(loaded?.fleet_indeterminate ?? false);
    }).catch(() => {
      if (alive) setSession(null);
    });
    return () => { alive = false; };
  }, []);

  if (session === undefined) return <div className="kbc-loading">Loading…</div>;
  if (session === null) return <LoginGate onLogin={(loggedIn) => {
    setFleetMutationBlocked(loggedIn.fleet_indeterminate);
    setSession(loggedIn);
  }} />;

  return (
    <div className="kbc-shell">
      <nav className="kbc-nav">
        <span className="kbc-brand">aimee-kb console</span>
        {session.break_glass && <span className="kbc-breakglass">break-glass session</span>}
        <NavLink to="/dashboard">Dashboard</NavLink>
        <NavLink to="/accounts">Accounts</NavLink>
        <NavLink to="/governance">Governance</NavLink>
        <NavLink to="/fleet">Fleet</NavLink>
        <NavLink to="/pipeline">Pipeline</NavLink>
        <NavLink to="/memory">Memory administration</NavLink>
        <NavLink to="/typed-facts">Legacy SQL typed facts</NavLink>
        <NavLink to="/memories">Legacy memory review</NavLink>
        <NavLink to="/settings">Settings</NavLink>
        <button
          type="button"
          className="kbc-logout"
          onClick={() => {
            void logout().finally(() => setSession(null));
          }}
          style={{ marginTop: 'auto' }}
        >
          Logout
        </button>
      </nav>
      <main className="kbc-main">
        <PageErrorBoundary key={location.pathname}>
        <Routes>
          <Route path="/dashboard" element={<ConsoleDashboard />} />
          <Route path="/accounts" element={<Accounts />} />
          <Route path="/governance" element={<Governance />} />
          <Route path="/fleet" element={<Fleet mutationBlocked={fleetMutationBlocked} onMutationBlocked={() => setFleetMutationBlocked(true)} />} />
          <Route path="/pipeline" element={<Pipeline />} />
          <Route path="/memory" element={<NativeMemory />} />
          <Route path="/typed-facts" element={<TypedFacts />} />
          <Route path="/memories" element={<Memories />} />
          <Route path="/settings" element={<Settings />} />
          <Route path="*" element={<Navigate to="/dashboard" replace />} />
        </Routes>
        </PageErrorBoundary>
      </main>
    </div>
  );
}

function LoginGate({ onLogin }: { onLogin: (s: SessionInfo) => void }) {
  const [idToken, setIdToken] = useState('');
  const [breakGlass, setBreakGlass] = useState('');
  const [err, setErr] = useState('');

  async function submit(payload: { id_token?: string; break_glass_bearer?: string }) {
    setErr('');
    try {
      onLogin(await login(payload));
    } catch (e) {
      setErr(String(e));
    }
  }

  return (
    <div className="kbc-login">
      <h1>aimee-kb console</h1>
      <p>Sign in with your OIDC identity token, or use break-glass recovery if enabled.</p>
      <label>
        OIDC id_token
        <textarea value={idToken} onChange={(e) => setIdToken(e.target.value)} rows={3} />
      </label>
      <button onClick={() => submit({ id_token: idToken })} disabled={!idToken}>
        Sign in
      </button>
      <details className="kbc-breakglass-form">
        <summary>Break-glass recovery</summary>
        <label>
          Console-admin bearer
          <input type="password" value={breakGlass} onChange={(e) => setBreakGlass(e.target.value)} />
        </label>
        <button onClick={() => submit({ break_glass_bearer: breakGlass })} disabled={!breakGlass}>
          Break-glass sign in
        </button>
      </details>
      {err && <p className="kbc-error">{err}</p>}
    </div>
  );
}
