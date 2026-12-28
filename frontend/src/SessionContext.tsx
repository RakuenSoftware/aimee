import { createContext, useCallback, useContext, useEffect, useMemo, useRef, useState } from 'react';
import type { ReactNode } from 'react';
import { apiFetch, getCsrf } from './api/client';
import { newAimeeSessionId as newAimeeSessionID } from './shared/sessionId';
import {
  cacheBelongsToAccount,
  validMessages,
  reconcileSessionMessages,
  legacyProviderAliasIDs,
  isPristineDefaultSession,
  mergePersistedSessions,
  sessionsForLocalCache,
  sessionsMissingFromServer,
  shouldOfferOwnerlessCacheImport,
  type PersistedChatSession,
  type SessionMessage,
  type SessionRecord,
} from './sessionPersistence';

/* A "session" is the app-level unit of work: one chat conversation bound to one
 * git project (plus the provider session ids that carry that conversation). The
 * authenticated server account is authoritative; localStorage is only a fast
 * metadata cache. Flat legacy messages remain read-only archives; canonical IR
 * owns the active conversation and model history. */
export interface Session extends SessionRecord {
  /** Legacy archive only; never active transcript or model history. */
  messages: SessionMessage[];
}

interface SessionCtx {
  sessions: Session[];
  activeId: string;
  active: Session | null;
  addSession: (name?: string) => string;
  closeSession: (id: string) => void;
  selectSession: (id: string) => void;
  renameSession: (id: string, name: string) => void;
  /* Merge a partial update into one session (project binding, sids, attach id). */
  patchSession: (id: string, patch: Partial<Omit<Session, 'messages'>>) => void;
}

const SESSIONS_KEY = 'aimee_sessions';
const ACTIVE_KEY = 'aimee_active_session';
const SERVER_SYNC_KEY = 'aimee_server_sessions_authoritative_v1';
const CACHE_OWNER_KEY = 'aimee_sessions_owner';
const LEGACY_TABS_KEY = 'aimee_chat_tabs';

function blankSession(name: string): Session {
  const id = newAimeeSessionID();
  return {
    id,
    name,
    projectRoot: '',
    projectName: '',
    claudeSid: '',
    aimeeSid: id,
    attachId: '',
    messages: [],
  };
}

interface LegacyTab {
  title?: string;
  sessionId?: string;
  aimeeSid?: string;
  sid?: string;
  messages?: SessionMessage[];
  workflowChannel?: string;
}

function loadLegacyTabs(): Map<string, LegacyTab> {
  const out = new Map<string, LegacyTab>();
  try {
    const parsed = JSON.parse(localStorage.getItem(LEGACY_TABS_KEY) || '[]') as LegacyTab[];
    if (Array.isArray(parsed)) {
      parsed.forEach((tab, index) => { if (tab && typeof tab === 'object') out.set(tab.sessionId || tab.aimeeSid || `legacy-${index}`, tab); });
    }
  } catch { /* ignore */ }
  return out;
}

function loadSessions(): Session[] {
  try {
    const raw = localStorage.getItem(SESSIONS_KEY);
    const legacyTabs = loadLegacyTabs();
    const parsed: Partial<Session>[] = raw ? JSON.parse(raw) : [...legacyTabs].map(([id, tab]) => ({
      id, name: tab.title, aimeeSid: tab.aimeeSid, claudeSid: tab.sid,
    }));
    if (Array.isArray(parsed) && parsed.length) {
      return parsed.map((session, i) => {
        const candidate = legacyTabs.get(session.id || '') ?? [...legacyTabs.values()].find(tab => tab.aimeeSid && tab.aimeeSid === session.aimeeSid);
        const legacy = !session.aimeeSid || !candidate?.aimeeSid || candidate.aimeeSid === session.aimeeSid ? candidate : undefined;
        const aimeeSid = (typeof session.aimeeSid === 'string' && session.aimeeSid) ||
          legacy?.aimeeSid || newAimeeSessionID();
        return {
          id: typeof session.id === 'string' && session.id ? session.id : aimeeSid,
          name: typeof session.name === 'string' && session.name ? session.name : `Session ${i + 1}`,
          projectRoot: typeof session.projectRoot === 'string' ? session.projectRoot : '',
          projectName: typeof session.projectName === 'string' ? session.projectName : '',
          claudeSid: (typeof session.claudeSid === 'string' && session.claudeSid) || legacy?.sid || '',
          aimeeSid,
          // Presence attachments are browser-process-local and cannot be resumed.
          attachId: '',
          workflowChannel: typeof session.workflowChannel === 'string' ? session.workflowChannel
            : typeof legacy?.workflowChannel === 'string' ? legacy.workflowChannel : undefined,
          messages: reconcileSessionMessages(validMessages(session.messages), validMessages(legacy?.messages)),
        };
      });
    }
  } catch { /* ignore */ }
  return [blankSession('Session 1')];
}

async function persistSession(session: Session, legacyProviderAliasID = ''): Promise<boolean> {
  try {
    const response = await apiFetch('/api/chat/session', {
      method: 'POST',
      body: JSON.stringify({
        id: session.aimeeSid,
        title: session.name,
        cwd: session.projectRoot,
        legacy_provider_alias_id: legacyProviderAliasID || undefined,
        // Only session metadata crosses this boundary; legacy transcript text
        // remains a read-only archive and never becomes canonical model history.
        // Provider ids are opaque resume credentials and are never imported
        // directly from browser storage. During the one-time legacy upgrade the
        // optional alias only asks the backend to transfer a binding already
        // present in this authenticated user's server-owned legacy row.
      }),
    });
    return response.ok;
  } catch {
    return false; // offline: the local cache remains available
  }
}

async function forgetSessionRequest(aimeeSid: string): Promise<boolean> {
  if (!aimeeSid) return true;
  try {
    const response = await fetch(`/api/chat/session?sid=${encodeURIComponent(aimeeSid)}`, {
      method: 'DELETE',
      headers: { 'X-CSRF-Token': getCsrf() },
    });
    return response.ok;
  } catch {
    return false;
  }
}

function forgetSession(aimeeSid: string): void {
  void forgetSessionRequest(aimeeSid);
}

const Ctx = createContext<SessionCtx | null>(null);

export function SessionProvider({
  children,
  initialUsername,
  enabled = true,
}: {
  children: ReactNode;
  initialUsername?: string;
  enabled?: boolean;
}) {
  const [sessions, setSessions] = useState<Session[]>(loadSessions);
  const sessionsRef = useRef<Session[]>(sessions);
  const refreshingRef = useRef(false);
  const initialUsernameRef = useRef(initialUsername?.trim() || '');
  const verifiedAccountRef = useRef('');
  const dirtySessionsRef = useRef(new Set<string>());
  const writesRef = useRef(new Map<string, Promise<boolean>>());
  const updateSessions = useCallback((next: Session[]) => {
    sessionsRef.current = next;
    setSessions(next);
  }, []);
  // Serialize metadata writes so an older request cannot restore an old project.
  const persistTracked = useCallback((session: Session) => {
    const id = session.aimeeSid;
    dirtySessionsRef.current.add(id);
    const previous = writesRef.current.get(id) ?? Promise.resolve(true);
    const write = previous.then(() => persistSession(session));
    writesRef.current.set(id, write);
    void write.then(ok => {
      if (writesRef.current.get(id) !== write) return;
      writesRef.current.delete(id);
      if (ok) dirtySessionsRef.current.delete(id);
    });
  }, []);
  const [restored, setRestored] = useState(!enabled);
  const [activeId, setActiveId] = useState<string>(() => {
    try { return localStorage.getItem(ACTIVE_KEY) || ''; } catch { return ''; }
  });

  // Keep an always-valid active id.
  useEffect(() => {
    if (!sessions.length) return;
    if (!sessions.some(session => session.id === activeId)) setActiveId(sessions[0].id);
  }, [sessions, activeId]);

  // Persist the fast browser cache. The account-scoped server remains the source
  // of truth after bootstrap succeeds.
  useEffect(() => {
    try { localStorage.setItem(SESSIONS_KEY, JSON.stringify(sessionsForLocalCache(sessions))); } catch { /* ignore */ }
  }, [sessions]);
  useEffect(() => {
    try { localStorage.setItem(ACTIVE_KEY, activeId); } catch { /* ignore */ }
  }, [activeId]);

  const refreshFromServer = useCallback(async () => {
    if (refreshingRef.current) return;
    refreshingRef.current = true;
    const atStart = new Map(sessionsRef.current.map(session => [session.id, session]));
    const dirtyAtStart = new Set(dirtySessionsRef.current);
    const controller = new AbortController();
    const timeout = window.setTimeout(() => controller.abort(), 10_000);
    let cacheVerified = false;
    const replaceUnverifiedCache = () => {
      if (cacheVerified) return;
      const next = [blankSession('Session 1')];
      updateSessions(next);
    };
    try {
      // Reuse the identity App.tsx already resolved on initial boot to avoid a
      // duplicate /api/auth/me round-trip; subsequent refreshes always re-verify.
      const preverified = initialUsernameRef.current;
      initialUsernameRef.current = '';
      let username = '';
      let sessionsResult: PromiseSettledResult<Response>;
      if (preverified) {
        username = preverified;
        verifiedAccountRef.current = username;
        [sessionsResult] = await Promise.allSettled([
          fetch('/api/chat/sessions', { signal: controller.signal }),
        ]);
      } else {
        // allSettled lets a successful identity response validate an owned cache
        // even when the sessions request is temporarily offline. A rejected
        // identity request can never authorize data loaded from browser storage.
        const [identityResult, fetchedSessions] = await Promise.allSettled([
          fetch('/api/auth/me', { signal: controller.signal }),
          fetch('/api/chat/sessions', { signal: controller.signal }),
        ]);
        sessionsResult = fetchedSessions;
        if (identityResult.status !== 'fulfilled' || !identityResult.value.ok) {
          // A transient focus-refresh failure cannot invalidate an account already
          // verified in this page. An explicit auth rejection still clears it.
          const rejected = identityResult.status === 'fulfilled' &&
            (identityResult.value.status === 401 || identityResult.value.status === 403);
          if (!rejected && verifiedAccountRef.current) cacheVerified = true;
          if (rejected) verifiedAccountRef.current = '';
          replaceUnverifiedCache();
          return;
        }
        const identity = await identityResult.value.json() as { username?: string };
        username = identity.username?.trim() || '';
        verifiedAccountRef.current = username;
      }

      let cachedOwner = '';
      try { cachedOwner = localStorage.getItem(CACHE_OWNER_KEY) || ''; } catch { /* ignore */ }
      let trustedCache = cacheBelongsToAccount(username, cachedOwner);
      cacheVerified = trustedCache;
      if (sessionsResult.status !== 'fulfilled') {
        replaceUnverifiedCache();
        return;
      }
      const response = sessionsResult.value;
      if (!trustedCache && !response.ok) {
        // Never render another account's cache just because session restore is
        // temporarily unavailable. A fresh placeholder is safe and stays local.
        replaceUnverifiedCache();
      }
      if (!response.ok) return;
      const body = await response.json() as unknown;
      if (!Array.isArray(body)) return;
      const remote = body as PersistedChatSession[];

      // Pre-account browser caches have no trustworthy owner. Never attach one
      // silently to the first person who logs in on a shared browser. Offer a
      // one-time, explicit binding only when there is real legacy state; a
      // mismatched stamped owner is never eligible for this path.
      if (shouldOfferOwnerlessCacheImport(username, cachedOwner, sessionsRef.current)) {
        const confirmed = window.confirm(
          `Import chats stored in this browser into the account “${username}”? ` +
          'Only continue if these chats belong to you.',
        );
        if (confirmed) {
          cachedOwner = username;
          trustedCache = true;
          cacheVerified = true;
          try { localStorage.setItem(CACHE_OWNER_KEY, username); } catch { /* ignore */ }
        }
      }
      let alreadyAuthoritative = false;
      try {
        const marker = localStorage.getItem(SERVER_SYNC_KEY) || '';
        alreadyAuthoritative = !trustedCache ||
          (username ? marker === username : marker === '1');
      } catch { /* ignore */ }

      // A cache owned by a different authenticated account is never a migration
      // source. Only the server's account-scoped rows participate in this merge.
      const local = trustedCache ? sessionsRef.current : [];
      const aliasIDs = alreadyAuthoritative ? [] : legacyProviderAliasIDs(local, remote);
      const aliases = new Set(aliasIDs);
      const canonicalRemote = remote.filter(session => !aliases.has(session.id));
      const legacy = alreadyAuthoritative ? [] : sessionsMissingFromServer(local, canonicalRemote);
      const merged = mergePersistedSessions(local, canonicalRemote, !alreadyAuthoritative);
      // The GET may predate a local create/rename/project change or a pending
      // write. Do not let that snapshot delete the chat or roll its binding back.
      for (const session of local) {
        const changed = atStart.get(session.id) !== session;
        if (!changed && !dirtyAtStart.has(session.aimeeSid) &&
            !dirtySessionsRef.current.has(session.aimeeSid)) continue;
        const index = merged.findIndex(candidate => candidate.id === session.id);
        if (index >= 0) merged[index] = session;
        else if (!isPristineDefaultSession(session)) merged.push(session);
      }
      const next = merged.length ? merged : [blankSession('Session 1')];
      updateSessions(next);

      // One-time upgrade path: seed server rows/transcripts that only existed in
      // localStorage before account-scoped persistence became authoritative.
      if (!alreadyAuthoritative) {
        const uploaded = await Promise.all(legacy.map(session => persistSession(
          session,
          aliases.has(session.claudeSid) ? session.claudeSid : '',
        )));
        const deleted = uploaded.every(Boolean)
          ? await Promise.all(aliasIDs.map(forgetSessionRequest))
          : [false];
        if (uploaded.every(Boolean) && deleted.every(Boolean)) {
          try {
            localStorage.setItem(SERVER_SYNC_KEY, username || '1');
            if (username) localStorage.setItem(CACHE_OWNER_KEY, username);
          } catch { /* ignore */ }
        }
        return;
      }
      try {
        localStorage.setItem(SERVER_SYNC_KEY, username || '1');
        if (username) localStorage.setItem(CACHE_OWNER_KEY, username);
      } catch { /* ignore */ }
    } catch {
      // Parsing failures and aborts are equivalent to an unavailable identity:
      // never expose an unverified cache after the loading gate is released.
      replaceUnverifiedCache();
    }
    finally {
      window.clearTimeout(timeout);
      refreshingRef.current = false;
      setRestored(true);
    }
  }, [updateSessions]);

  useEffect(() => {
    if (!enabled) {
      setRestored(true);
      return;
    }
    void refreshFromServer();
  }, [enabled, refreshFromServer]);

  // Pull in sessions created, renamed, or closed on another device during a
  // long-lived browser session. The server remains authoritative; focus and a
  // transition back to a visible tab are cheap reconciliation points.
  useEffect(() => {
    if (!enabled) return;
    const refreshWhenVisible = () => {
      if (document.visibilityState === 'visible') void refreshFromServer();
    };
    window.addEventListener('focus', refreshWhenVisible);
    document.addEventListener('visibilitychange', refreshWhenVisible);
    return () => {
      window.removeEventListener('focus', refreshWhenVisible);
      document.removeEventListener('visibilitychange', refreshWhenVisible);
    };
  }, [enabled, refreshFromServer]);

  const addSession = useCallback((name?: string) => {
    const session = blankSession(name && name.trim() ? name.trim() : `Session ${Date.now() % 100000}`);
    updateSessions([...sessionsRef.current, session]);
    setActiveId(session.id);
    persistTracked(session);
    return session.id;
  }, [persistTracked, updateSessions]);

  const closeSession = useCallback((id: string) => {
    const target = sessionsRef.current.find(session => session.id === id);
    if (target) {
      const pending = writesRef.current.get(target.aimeeSid) ?? Promise.resolve(true);
      void pending.then(() => forgetSession(target.aimeeSid));
    }
    const remaining = sessionsRef.current.filter(session => session.id !== id);
    const next = remaining.length ? remaining : [blankSession('Session 1')];
    updateSessions(next);
    setActiveId(current => current === id ? next[0].id : current);
  }, [updateSessions]);

  const selectSession = useCallback((id: string) => setActiveId(id), []);

  const patchSession = useCallback((id: string, patch: Partial<Omit<Session, 'messages'>>) => {
    // JS callers cannot turn a metadata update into a second transcript writer.
    const { messages: ignoredMessages, ...metadata } = patch as Partial<Session>;
    void ignoredMessages;
    if (Object.keys(metadata).length === 0) return;
    const session = sessionsRef.current.find(candidate => candidate.id === id);
    if (!session) return;
    const next = { ...session, ...metadata,
      messages: metadata.aimeeSid && metadata.aimeeSid !== session.aimeeSid ? [] : session.messages };
    updateSessions(sessionsRef.current.map(candidate => candidate.id === id ? next : candidate));
    if (next.aimeeSid !== session.aimeeSid) {
      const pending = writesRef.current.get(session.aimeeSid) ?? Promise.resolve(true);
      void pending.then(() => forgetSession(session.aimeeSid));
    }
    persistTracked(next);
  }, [persistTracked, updateSessions]);

  const renameSession = useCallback((id: string, name: string) => {
    const normalized = name.trim();
    if (normalized) patchSession(id, { name: normalized });
  }, [patchSession]);

  const active = useMemo(
    () => sessions.find(session => session.id === activeId) || sessions[0] || null,
    [sessions, activeId],
  );

  const value = useMemo<SessionCtx>(() => ({
    sessions,
    activeId: active?.id ?? '',
    active,
    addSession,
    closeSession,
    selectSession,
    renameSession,
    patchSession,
  }), [sessions, active, addSession, closeSession, selectSession, renameSession, patchSession]);

  return (
    <Ctx.Provider value={value}>
      {restored ? children : (
        <div style={{ padding: 24, fontFamily: 'system-ui', color: 'var(--sg-text-faint)' }}>Loading chats…</div>
      )}
    </Ctx.Provider>
  );
}

export function useSessions(): SessionCtx {
  const ctx = useContext(Ctx);
  if (!ctx) throw new Error('useSessions must be used within a SessionProvider');
  return ctx;
}
