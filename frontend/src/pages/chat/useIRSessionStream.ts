import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import type { MutableRefObject } from 'react';
import { parseJSON, stringifyJSON } from '../../ir/json';
import { emptySession, reduceSessionBatch } from '../../ir/session';
import type { Envelope, SessionState } from '../../ir/session';
import type { ControlReply } from '../../ir/ControlCard';

export interface UseIRSessionStreamOptions {
  activeAimeeSid: string;
  activeAttached: boolean;
  activeContextSid: MutableRefObject<string>;
  irReconnect: number;
  onCommittedState: MutableRefObject<(owner: string, state: SessionState) => void>;
}

export function useIRSessionStream({
  activeAimeeSid,
  activeAttached,
  activeContextSid,
  irReconnect,
  onCommittedState,
}: UseIRSessionStreamOptions) {
  const irSessions = useRef<Record<string, SessionState>>({});
  const irPending = useRef<Record<string, Map<string, Envelope>>>({});
  const irFlush = useRef<number | null>(null);
  const [, setIRRevision] = useState(0);
  const [irTransportErrors, setIRTransportErrors] = useState<Record<string, string>>({});
  const failedHistory = useRef(new Set<string>());
  const historyGeneration = useRef(new Map<string, number>());
  const [irReady, setIRReady] = useState<Record<string, boolean>>({});
  const irReadyRef = useRef<Record<string, boolean>>({});
  const presenceSseRef = useRef<EventSource | null>(null);

  const updateIRReady = useCallback((sid: string, ready: boolean) => {
    irReadyRef.current[sid] = ready;
    setIRReady(prev => prev[sid] === ready ? prev : { ...prev, [sid]: ready });
  }, []);

  const ingestIR = useCallback((owner: string, raw: Record<string, unknown>) => {
    if (raw.status === 'error') throw new Error(String(raw.message || 'Session capture failed'));
    const envelope = raw as unknown as Envelope;
    if (envelope.version !== 1 || envelope.session_id !== owner || typeof envelope.sequence !== 'string' || !/^[1-9][0-9]*$/.test(envelope.sequence))
      throw new Error('Invalid canonical session envelope');
    let state = irSessions.current[owner] ?? emptySession(owner);
    if (BigInt(envelope.sequence) <= BigInt(state.sequence)) return;
    const pending = irPending.current[owner] ?? new Map<string, Envelope>();
    const previous = pending.get(envelope.sequence);
    if (previous && previous.event_id !== envelope.event_id) throw new Error('Conflicting session sequence');
    pending.set(envelope.sequence, envelope);
    if (pending.size > 4096) throw new Error('Session replay gap exceeds buffer limit');
    const readyBatch: Envelope[] = [];
    let expectedSeq = BigInt(state.sequence) + 1n;
    for (;;) {
      const next = String(expectedSeq);
      const event = pending.get(next);
      if (!event) break;
      readyBatch.push(event);
      pending.delete(next);
      expectedSeq += 1n;
    }
    if (readyBatch.length > 0) {
      state = reduceSessionBatch(state, readyBatch);
    }
    irPending.current[owner] = pending;
    irSessions.current[owner] = state;
    onCommittedState.current(owner, state);
    if (irFlush.current === null) irFlush.current = window.setTimeout(() => {
      irFlush.current = null; setIRRevision(n => n + 1);
    }, 50);
  }, [onCommittedState]);

  useEffect(() => () => { if (irFlush.current !== null) window.clearTimeout(irFlush.current); }, []);

  /* Subscribe to the active session's unified-presence event stream so the UI
   * can show when aimee is responding on another surface (CLI/TUI, another
   * tab). Only meaningful once the tab has attached (presence exists). */
  useEffect(() => {
    if (!activeAimeeSid || !activeAttached) return;
    let disposed = false;
    updateIRReady(activeAimeeSid, false);
    const state = irSessions.current[activeAimeeSid] ?? emptySession(activeAimeeSid);
    const es = new EventSource(`/api/chat/session-events?format=ir&sid=${encodeURIComponent(activeAimeeSid)}&cursor=${state.sequence}`);
    presenceSseRef.current = es;
    es.addEventListener('error', () => {
      if (disposed) return;
      failedHistory.current.add(activeAimeeSid);
      historyGeneration.current.set(activeAimeeSid, (historyGeneration.current.get(activeAimeeSid) ?? 0) + 1);
      disposed = true;
      updateIRReady(activeAimeeSid, false);
      // EventSource hides HTTP refusal details. Keep history and drafts, but
      // withdraw controls until an explicit reconnect completes canonical replay.
      setIRTransportErrors(prev => ({ ...prev, [activeAimeeSid]: 'Conversation connection failed. Reconnect to load the latest history.' }));
      es.close();
    });
    es.addEventListener('replay_complete', (event: MessageEvent<string>) => {
      if (disposed) return;
      try {
        const ready = parseJSON(event.data) as { session_id?: string; cursor?: string };
        const cursor = irSessions.current[activeAimeeSid]?.sequence ?? '0';
        if (ready.session_id !== activeAimeeSid || typeof ready.cursor !== 'string' ||
            !/^(0|[1-9][0-9]*)$/.test(ready.cursor) || BigInt(ready.cursor) > BigInt(cursor))
          throw new Error('Invalid conversation replay boundary');
        failedHistory.current.delete(activeAimeeSid);
        updateIRReady(activeAimeeSid, true);
        setIRTransportErrors(prev => prev[activeAimeeSid] ? { ...prev, [activeAimeeSid]: '' } : prev);
      } catch (error) {
        failedHistory.current.add(activeAimeeSid);
        historyGeneration.current.set(activeAimeeSid, (historyGeneration.current.get(activeAimeeSid) ?? 0) + 1);
        disposed = true;
        updateIRReady(activeAimeeSid, false);
        setIRTransportErrors(prev => ({ ...prev, [activeAimeeSid]: error instanceof Error ? error.message : 'Session replay failed' }));
        es.close();
      }
    });
    es.addEventListener('ir', (event: MessageEvent<string>) => {
      if (disposed) return;
      try {
        ingestIR(activeAimeeSid, parseJSON(event.data) as Record<string, unknown>);
        setIRTransportErrors(prev => prev[activeAimeeSid] ? { ...prev, [activeAimeeSid]: '' } : prev);
      } catch (error) {
        failedHistory.current.add(activeAimeeSid);
        historyGeneration.current.set(activeAimeeSid, (historyGeneration.current.get(activeAimeeSid) ?? 0) + 1);
        disposed = true;
        updateIRReady(activeAimeeSid, false);
        setIRTransportErrors(prev => ({ ...prev, [activeAimeeSid]: error instanceof Error ? error.message : 'Session replay failed' }));
        es.close();
      }
    });
    return () => {
      disposed = true;
      updateIRReady(activeAimeeSid, false);
      historyGeneration.current.set(activeAimeeSid, (historyGeneration.current.get(activeAimeeSid) ?? 0) + 1);
      es.close();
      if (presenceSseRef.current === es) presenceSseRef.current = null;
    };
  }, [activeAimeeSid, activeAttached, irReconnect, updateIRReady, ingestIR]);

  const canonicalState = irSessions.current[activeAimeeSid];
  const fallbackSession = useMemo(() => emptySession(activeAimeeSid), [activeAimeeSid]);
  // Execution activity is a canonical projection, not separately copied UI state.
  // Keeping a second state/effect pair can lag a replayed running turn.
  const remoteTurnActive = !!irReady[activeAimeeSid] && !!canonicalState?.activeTurns.length;

  const submittedControls = useRef(new Set<string>());
  const [pendingReplies, setPendingReplies] = useState<Record<string, ReadonlySet<string>>>({});
  const replyControl = useCallback(async (requestId: string, reply: ControlReply, sessionId = activeAimeeSid) => {
    if (activeContextSid.current !== activeAimeeSid || !irReadyRef.current[activeAimeeSid] || failedHistory.current.has(activeAimeeSid))
      throw new Error('Reconnect this conversation before replying.');
    // Child views guard their own live canonical owner before forwarding here.
    if (sessionId === activeAimeeSid) {
      const control = irSessions.current[sessionId]?.controls[requestId];
      if (!control || control.closed || control.response) throw new Error('This request is no longer awaiting a reply.');
    }
    const key = `${sessionId}\0${requestId}`;
    if (submittedControls.current.has(key)) return;
    submittedControls.current.add(key);
    setPendingReplies(prev => ({ ...prev, [sessionId]: new Set([...(prev[sessionId] ?? []), requestId]) }));
    try {
      const response = await fetch('/api/chat/control-reply', {
        method: 'POST', headers: { 'Content-Type': 'application/json' },
        body: stringifyJSON({ session_id: sessionId, request_id: requestId, reply }),
      });
      const body = await response.json().catch(() => ({})) as { error?: string };
      if (!response.ok) throw new Error(body.error || 'Could not send the reply');
    } catch (error) {
      submittedControls.current.delete(key);
      setPendingReplies(prev => {
        const remaining = new Set(prev[sessionId]); remaining.delete(requestId);
        return { ...prev, [sessionId]: remaining };
      });
      throw error;
    }
  }, [activeAimeeSid, activeContextSid]);

  return {
    irSessions,
    irPending,
    irReady,
    irReadyRef,
    irTransportErrors,
    setIRTransportErrors,
    failedHistory,
    historyGeneration,
    updateIRReady,
    ingestIR,
    canonicalState,
    fallbackSession,
    remoteTurnActive,
    pendingReplies,
    replyControl,
  };
}
