import { useCallback, useEffect, useRef, useState } from 'react';
import type { MutableRefObject, RefObject } from 'react';
import { apiFetch, isAbortError, withBasePath } from '../../api/client';
import { parseJSON } from '../../ir/json';
import { operatorCancelError } from '../../ir/interruption';
import type { SessionState } from '../../ir/session';
import type { Session } from '../../SessionContext';
import type { ChatComposerHandle } from './ChatComposer';
import {
  newOriginalInputOperationUUID,
  type QueuedChatSend,
  type SidWork,
} from './chatTypes';

export interface UseChatSendQueueOptions {
  activeSession: Session | null;
  activeSessionMatched: boolean;
  activeContextSid: MutableRefObject<string>;
  sessionOwners: MutableRefObject<Session[]>;
  patchSession: (id: string, patch: Partial<Omit<Session, 'messages'>>) => void;
  irSessions: MutableRefObject<Record<string, SessionState>>;
  irReady: Record<string, boolean>;
  irReadyRef: MutableRefObject<Record<string, boolean>>;
  failedHistory: MutableRefObject<Set<string>>;
  historyGeneration: MutableRefObject<Map<string, number>>;
  ensureAttachment: (sid: string) => Promise<string>;
  ingestIR: (owner: string, raw: Record<string, unknown>) => void;
  composerRef: RefObject<ChatComposerHandle | null>;
  atBottomRef: MutableRefObject<boolean>;
  onLspDiagnostics: (diag: { errors: number; warnings: number; active_servers: number } | null) => void;
  primaryPending: boolean;
  personaPending: boolean;
}

export function useChatSendQueue({
  activeSession,
  activeSessionMatched,
  activeContextSid,
  sessionOwners,
  patchSession,
  irSessions,
  irReady,
  irReadyRef,
  failedHistory,
  historyGeneration,
  ensureAttachment,
  ingestIR,
  composerRef,
  atBottomRef,
  onLspDiagnostics,
  primaryPending,
  personaPending,
}: UseChatSendQueueOptions) {
  const [workBySid, setWorkBySid] = useState<Record<string, SidWork>>({});
  const activeWork = workBySid[activeSession?.aimeeSid ?? ''];
  const working = !!activeWork && (activeWork.pending > 0 || activeWork.queued > 0);
  const stoppingSessions = useRef(new Set<string>());
  const activeSendAbortRefs = useRef<Map<AbortController, string>>(new Map());
  const sendQueuesRef = useRef<Map<string, QueuedChatSend[]>>(new Map());
  const sendDrainingRef = useRef<Set<string>>(new Set());
  const sendQueueVersionRef = useRef(0);
  const pendingTitles = useRef(new Map<string, { version: number; sessionId?: string; title: string; operationUUID: string }>());
  const [retainedSendDrafts, setRetainedSendDrafts] = useState<Record<string, string>>({});
  const [sendErrors, setSendErrors] = useState<Record<string, string>>({});

  const ownsQueuedOrigin = useCallback((item: QueuedChatSend) => sessionOwners.current.some(session =>
    session.id === item.sessionId && session.aimeeSid === item.originSid && session.projectRoot === item.projectRoot), [sessionOwners]);

  const titleFromCommittedUser = useCallback((owner: string, state: SessionState) => {
    const pending = pendingTitles.current.get(owner);
    if (!pending) return;
    const message = state.messages.find(message => message.role === 'user' && message.complete &&
      message.blocks.every(block => {
        const attachment = (block as typeof block & { input_attachment?: { operation_uuid?: unknown } }).input_attachment;
        return !attachment || attachment.operation_uuid === pending.operationUUID;
      }));
    if (!message) return;
    pendingTitles.current.delete(owner);
    const session = sessionOwners.current.find(session => session.aimeeSid === owner);
    if (pending.version !== sendQueueVersionRef.current || !session ||
        session.id !== pending.sessionId || session.name !== pending.title) return;
    const text = message.blocks.filter(block => block.type === 'text').map(block => block.text ?? '').join('\n');
    if (!text) return;
    const title = text.substring(0, 30) + (text.length > 30 ? '…' : '');
    patchSession(session.id, { name: title });
  }, [patchSession, sessionOwners]);

  function pushToSendQueue(sid: string, item: QueuedChatSend): void {
    let q = sendQueuesRef.current.get(sid);
    if (!q) {
      q = [];
      sendQueuesRef.current.set(sid, q);
    }
    q.push(item);
  }

  /* Rebuild per-sid pending/queued counts from the live send refs. Sids with no
   * work at all are dropped so the map only holds active sessions. */
  const recomputeWorkCounts = useCallback((): void => {
    const pending = new Map<string, number>();
    activeSendAbortRefs.current.forEach(sid => pending.set(sid, (pending.get(sid) ?? 0) + 1));
    const queued = new Map<string, number>();
    for (const q of sendQueuesRef.current.values())
      for (const it of q) queued.set(it.originSid, (queued.get(it.originSid) ?? 0) + 1);
    setWorkBySid(prev => {
      const next: Record<string, SidWork> = {};
      const sids = new Set<string>([...Object.keys(prev), ...pending.keys(), ...queued.keys()]);
      for (const sid of sids) {
        const p = pending.get(sid) ?? 0;
        const q = queued.get(sid) ?? 0;
        if (p === 0 && q === 0) continue;
        next[sid] = { pending: p, queued: q };
      }
      const pk = Object.keys(prev);
      const nk = Object.keys(next);
      if (pk.length === nk.length && pk.every(k => {
        const a = prev[k], b = next[k];
        return b && a.pending === b.pending && a.queued === b.queued;
      })) return prev;
      return next;
    });
  }, []);

  const abortActiveSends = useCallback((): void => {
    sendQueueVersionRef.current++;
    pendingTitles.current.clear();
    sendQueuesRef.current.clear();
    /* Do NOT clear sendDrainingRef here: a drainer mid-`await sendQueuedMessage`
     * still owns its sid and will self-remove in its own finally. Clearing it
     * would let a re-enqueue (same sid, post-abort) start a SECOND drainer while
     * the first is still unwinding — two concurrent turns on one pane, which the
     * server rejects with presence_busy. The version bump above + the cleared
     * queues make the in-flight drainer a no-op as it unwinds. */
    activeSendAbortRefs.current.forEach((_sid, controller) => controller.abort());
    activeSendAbortRefs.current.clear();
    setWorkBySid({});
  }, []);

  useEffect(() => () => { abortActiveSends(); }, [abortActiveSends]);

  async function sendQueuedMessage(item: QueuedChatSend) {
    const text = item.message.blocks.map(block => block.text ?? '').join('');
    if (item.version !== sendQueueVersionRef.current) return;

    const aimeeSid = item.originSid;
    const controller = new AbortController();
    activeSendAbortRefs.current.set(controller, aimeeSid);
    recomputeWorkCounts();

    let dispatchStarted = false;
    try {
      setSendErrors(prev => prev[aimeeSid] ? { ...prev, [aimeeSid]: '' } : prev);
      // The same admitted surface owns preferences, replay and sends. Never
      // reuse a persisted/dead attachment or dispatch after admission failed.
      const attachId = await ensureAttachment(aimeeSid);
      if (item.version !== sendQueueVersionRef.current) return;
      if (activeContextSid.current !== aimeeSid || !ownsQueuedOrigin(item) || !irReadyRef.current[aimeeSid] || failedHistory.current.has(aimeeSid) || item.historyVersion !== (historyGeneration.current.get(aimeeSid) ?? 0)) {
        throw new Error('Conversation connection changed before sending. Your unsent message is retained.');
      }
      item.operationUUID ??= newOriginalInputOperationUUID();
      const owner = sessionOwners.current.find(session => session.id === item.sessionId);
      if (owner && !(irSessions.current[aimeeSid]?.messages.length)) {
        // Only the committed canonical User row may provide a persisted title.
        pendingTitles.current.set(aimeeSid, { version: item.version, sessionId: item.sessionId,
          title: owner.name, operationUUID: item.operationUUID });
      }
      dispatchStarted = true;
      const resp = await apiFetch('/api/chat/send', {
        method: 'POST',
        signal: controller.signal,
        body: JSON.stringify({
          message: item.message,
          aimee_session_id: aimeeSid,
          original_input_operation_uuid: item.operationUUID,
          attach_id: attachId,
          cwd: item.projectRoot,
        }),
      });

      if (resp.status === 401) {
        window.location.href = withBasePath('/login');
        return;
      }
      if (!resp.ok || !resp.body) {
        const respText = await resp.text();
        let msg = respText || `HTTP ${resp.status}`;
        try {
          const parsed = JSON.parse(respText) as { error?: string; message?: string };
          msg = parsed.error ?? parsed.message ?? msg;
        } catch { /* ignore */ }
        throw new Error(msg);
      }

      const reader = resp.body.getReader();
      const decoder = new TextDecoder();
      let buf = '';
      let evtType: string | null = null;

      const processSseBuffer = (flush: boolean): boolean => {
        const lines = buf.split('\n');
        buf = lines.pop() ?? '';
        if (flush && buf.length > 0) {
          lines.push(buf);
          buf = '';
        }

        for (const rawLine of lines) {
          const line = rawLine.endsWith('\r') ? rawLine.slice(0, -1) : rawLine;
          if (line === '') {
            evtType = null;
            continue;
          }
          if (line.startsWith('event: ')) {
            evtType = line.slice(7).trim();
          } else if (line.startsWith('data: ') && evtType) {
            try {
              const data = parseJSON(line.slice(6)) as Record<string, unknown>;
              if (evtType === 'ir') {
                ingestIR(aimeeSid, data);
                evtType = null;
                continue;
              }

              if (controller.signal.aborted || !activeSendAbortRefs.current.has(controller)) {
                return false;
              }
              throw new Error(evtType === 'error' ? String(data.message || 'Chat transport failed') : `Unsupported chat event: ${evtType}`);
            } catch (error) {
              throw error instanceof Error ? error : new Error('Invalid session event');
            }
          }
        }
        return true;
      };

      let streamDone = false;
      try {
        while (true) {
          const { done, value } = await reader.read();
          if (done) {
            streamDone = true;
            buf += decoder.decode();
            if (!processSseBuffer(true)) return;
            break;
          }
          if (controller.signal.aborted || !activeSendAbortRefs.current.has(controller)) return;
          buf += decoder.decode(value, { stream: true });
          if (!processSseBuffer(false)) return;
        }
      } finally {
        if (!streamDone) void reader.cancel().catch(() => {});
      }
    } catch (e) {
      // A rejected admission is definitely unsent; once fetch starts its outcome
      // may be ambiguous, so never restore or automatically retry that request.
      if (!dispatchStarted && item.version === sendQueueVersionRef.current) {
        setRetainedSendDrafts(prev => ({ ...prev, [aimeeSid]: prev[aimeeSid] && prev[aimeeSid] !== text ? `${prev[aimeeSid]}\n\n${text}` : text }));
        if (activeContextSid.current === aimeeSid) composerRef.current?.restoreIfEmpty(text);
      }
      if (isAbortError(e)) return;
      const errMsg = e instanceof Error ? e.message : 'Unknown error';
      setSendErrors(prev => ({ ...prev, [aimeeSid]: errMsg }));
    } finally {
      // The durable IR log owns the transcript; keep local tab metadata current.
      fetch('/api/lsp/diagnostics/summary').then(r => r.json()).then((d: { errors: number; warnings: number; active_servers: number }) => {
        onLspDiagnostics(d.active_servers > 0 ? d : null);
      }).catch(() => {});
      activeSendAbortRefs.current.delete(controller);
      recomputeWorkCounts();
      composerRef.current?.focus();
    }
  }

  /* Drain one session's queue. A drainer runs per aimeeSid: at most one per
   * session (so a session's turns stay ordered), but different sessions drain
   * concurrently — sending on one tab never waits on another tab's turn. */
  async function drainSendQueue(sid: string) {
    if (sendDrainingRef.current.has(sid)) return;
    sendDrainingRef.current.add(sid);
    try {
      for (;;) {
        const q = sendQueuesRef.current.get(sid);
        if (!q || q.length === 0) break;
        const item = q.shift()!;
        recomputeWorkCounts();
        if (item.version !== sendQueueVersionRef.current) continue;
        await sendQueuedMessage(item);
      }
    } finally {
      sendDrainingRef.current.delete(sid);
      const q = sendQueuesRef.current.get(sid);
      if (q && q.length > 0) {
        void drainSendQueue(sid);
      } else {
        sendQueuesRef.current.delete(sid);
      }
    }
  }

  function enqueueChatMessage(origin: QueuedChatSend) {
    const { originSid } = origin;
    atBottomRef.current = true;
    pushToSendQueue(originSid, origin);
    recomputeWorkCounts();
    void drainSendQueue(originSid);
  }

  // Explicitly stop the exact canonical turn, then send this new text once.
  // Cancellation acknowledgement alone is not a claim that effects have stopped.
  async function steerInterrupt(origin: QueuedChatSend) {
    const { originSid: sid, version, historyVersion } = origin;
    const text = origin.message.blocks.map(block => block.text ?? '').join('');
    if (stoppingSessions.current.has(sid)) return;
    const turnIds = irSessions.current[sid]?.activeTurns ?? [];
    if (!ownsQueuedOrigin(origin) || !irReadyRef.current[sid] || turnIds.length !== 1) {
      setSendErrors(prev => ({ ...prev, [sid]: 'Wait for the running turn to appear in conversation history before stopping it. Your message is retained.' }));
      return;
    }
    const turnId = turnIds[0];
    stoppingSessions.current.add(sid);
    setSendErrors(prev => ({ ...prev, [sid]: '' }));
    try {
      const resp = await apiFetch('/api/chat/cancel', {
        method: 'POST',
        body: JSON.stringify({ session_id: sid, turn_id: turnId }),
      });
      if (resp.status === 401) { window.location.href = withBasePath('/login'); return; }
      if (!resp.ok) throw new Error('Could not stop the selected turn. Your message is retained.');
      const reply = await resp.json() as { status?: string; session_id?: string; turn_id?: string; disposition?: string; terminal_sequence?: string };
      if (reply.status !== 'ok' || reply.session_id !== sid || reply.turn_id !== turnId ||
          !['stopping', 'cancelled'].includes(reply.disposition ?? '') ||
          (reply.disposition === 'cancelled' && (typeof reply.terminal_sequence !== 'string' || !/^[1-9][0-9]*$/.test(reply.terminal_sequence))))
        throw new Error('Cancellation was not confirmed for this turn. Your message is retained.');
      const deadline = Date.now() + 30000;
      while (!irSessions.current[sid]?.terminalSources[turnId]) {
        if (version !== sendQueueVersionRef.current || activeContextSid.current !== sid)
          throw new Error('Conversation changed while stopping. Your message is retained; select the conversation before continuing.');
        if (Date.now() >= deadline) throw new Error('The turn is still stopping. Your message is retained; wait for its terminal status before continuing.');
        await new Promise(resolve => window.setTimeout(resolve, 100));
      }
      const terminal = irSessions.current[sid].terminalSources[turnId];
      if (reply.disposition === 'cancelled' && (terminal.sequence !== reply.terminal_sequence ||
          terminal.event_id !== `operator-cancel:${turnId}` || terminal.status !== 'cancelled' || terminal.error !== operatorCancelError))
        throw new Error('The exact operator cancellation is not present in history. Your message is retained.');
      if (version !== sendQueueVersionRef.current || activeContextSid.current !== sid ||
          (irSessions.current[sid]?.activeTurns.length ?? 0) !== 0)
        throw new Error('Conversation changed while stopping. Your message is retained; select the conversation before continuing.');
      if (activeContextSid.current !== sid || !ownsQueuedOrigin(origin) || !irReadyRef.current[sid] || failedHistory.current.has(sid) || historyVersion !== (historyGeneration.current.get(sid) ?? 0))
        throw new Error('Conversation connection changed while stopping. Your message is retained; review it before sending.');
      composerRef.current?.clearIfMatches(text);
      pushToSendQueue(sid, origin);
      recomputeWorkCounts();
      void drainSendQueue(sid);
    } catch (error) {
      setRetainedSendDrafts(prev => ({ ...prev, [sid]: prev[sid] && prev[sid] !== text ? `${prev[sid]}\n\n${text}` : text }));
      setSendErrors(prev => ({ ...prev, [sid]: error instanceof Error ? error.message : 'Could not stop this turn. Your message is retained.' }));
    } finally { stoppingSessions.current.delete(sid); }
  }

  function sendMessage(rawText: string): boolean {
    const text = rawText.trim();
    if (!text || primaryPending || personaPending) return false;

    const owner = activeSession;
    const sid = owner?.aimeeSid ?? '';
    if (!owner || !activeSessionMatched || !sid || activeContextSid.current !== sid || !irReadyRef.current[sid] || failedHistory.current.has(sid)) return false;
    const origin: QueuedChatSend = { message: { role: 'user', blocks: [{ type: 'text', text }] }, sessionId: owner.id, originSid: sid, projectRoot: owner.projectRoot,
      version: sendQueueVersionRef.current, historyVersion: historyGeneration.current.get(sid) ?? 0 };
    if (retainedSendDrafts[sid] === text) setRetainedSendDrafts(prev => { const next = { ...prev }; delete next[sid]; return next; });
    let clientInflight = false;
    activeSendAbortRefs.current.forEach(s => { if (s === sid) clientInflight = true; });
    if (sid && (clientInflight || (!!irReady[sid] && !!irSessions.current[sid]?.activeTurns.length))) {
      atBottomRef.current = true;
      void steerInterrupt(origin);
      return false;
    }

    enqueueChatMessage(origin);
    return true;
  }

  return {
    working,
    retainedSendDrafts,
    setRetainedSendDrafts,
    sendErrors,
    setSendErrors,
    titleFromCommittedUser,
    abortActiveSends,
    sendMessage,
  };
}
