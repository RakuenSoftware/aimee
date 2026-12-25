import { parseJSON, stringifyJSON } from '../ir/json';
import './chat.css';
import { mergeChannelMessages, type ChannelMessage } from './chat/channelMessages';
import { useSessionPreference } from './chat/useSessionPreference';
import { useEffect, useRef, useState, useCallback } from 'react';
import { AutoGrowTextarea, Button, Tabs, TypingIndicator, tokens } from '@rakuensoftware/smoothgui';
import { BootstrapBanner } from './chat/ChatPrimitives';
import ProjectPicker from '../components/ProjectPicker';
import { useSessions } from '../SessionContext';
import IRTranscript from '../ir/Transcript';
import { emptySession, reduceSession } from '../ir/session';
import { operatorCancelError } from '../ir/interruption';
import type { Envelope, Message, SessionState } from '../ir/session';
import type { ControlReply } from '../ir/ControlCard';
import {
  ChannelSidebar,
  ChannelView,
  ContextPanel,
  PluginsPanel,
  RulesPanel,
  TRANSCRIPT_WINDOW,
  TRANSCRIPT_WINDOW_STEP,
  WorkflowStatusCard,
  isAbortError,
  loadActiveChannel,
  loadRulesBannerDismissed,
  newAimeeSessionId,
  newOriginalInputOperationUUID,
  saveActiveChannel,
  saveRulesBannerDismissed,
  type BootstrapStack,
  type BootstrapStatus,
  type ChannelInfo,
  type MetricRow,
  type ModelInfo,
  type PersonaInfo,
  type PluginInfo,
  type QueuedChatSend,
  type SidWork,
  type WorkflowSessionInfo,
} from './chat/ChatSidePanels';

/* ---- Main Chat component ---- */

export default function Chat() {
  const { sessions, active: activeSession, patchSession } = useSessions();
  const activeContextSid = useRef(activeSession?.aimeeSid ?? '');
  activeContextSid.current = activeSession?.aimeeSid ?? '';
  const sessionOwners = useRef(sessions);
  sessionOwners.current = sessions;
  const ownsQueuedOrigin = (item: QueuedChatSend) => sessionOwners.current.some(session =>
    session.id === item.sessionId && session.aimeeSid === item.originSid && session.projectRoot === item.projectRoot);
  const [rulesStatus, setRulesStatus] = useState('');
  const irSessions = useRef<Record<string, SessionState>>({});
  const pendingTitles = useRef(new Map<string, { version: number; sessionId?: string; title: string; operationUUID: string }>());
  function titleFromCommittedUser(owner: string, state: SessionState) {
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
  }
  const irPending = useRef<Record<string, Map<string, Envelope>>>({});
  const irFlush = useRef<number | null>(null);
  const [, setIRRevision] = useState(0);
  const [irTransportErrors, setIRTransportErrors] = useState<Record<string, string>>({});
  const failedHistory = useRef(new Set<string>());
  const historyGeneration = useRef(new Map<string, number>());
  const [retainedSendDrafts, setRetainedSendDrafts] = useState<Record<string, string>>({});
  const [sendErrors, setSendErrors] = useState<Record<string, string>>({});
  const [irReady, setIRReady] = useState<Record<string, boolean>>({});
  const irReadyRef = useRef<Record<string, boolean>>({});
  const updateIRReady = useCallback((sid: string, ready: boolean) => {
    irReadyRef.current[sid] = ready;
    setIRReady(prev => prev[sid] === ready ? prev : { ...prev, [sid]: ready });
  }, []);
  const [irReconnect, setIRReconnect] = useState(0);
  function ingestIR(owner: string, raw: Record<string, unknown>) {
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
    for (;;) {
      const next = String(BigInt(state.sequence) + 1n);
      const event = pending.get(next);
      if (!event) break;
      state = reduceSession(state, event); pending.delete(next);
    }
    irPending.current[owner] = pending;
    irSessions.current[owner] = state;
    titleFromCommittedUser(owner, state);
    if (irFlush.current === null) irFlush.current = window.setTimeout(() => {
      irFlush.current = null; setIRRevision(n => n + 1);
    }, 50);
  }
  useEffect(() => () => { if (irFlush.current !== null) window.clearTimeout(irFlush.current); }, []);

  // Work (in-flight/queued sends + iteration progress) keyed by the owning tab's
  // aimeeSid, so the busy indicator reflects the ACTIVE tab alone — sending on one
  // tab no longer shows "working" on every other tab. Derived values below.
  const [workBySid, setWorkBySid] = useState<Record<string, SidWork>>({});
  const activeWork = workBySid[activeSession?.aimeeSid ?? ''];
  const working = !!activeWork && (activeWork.pending > 0 || activeWork.queued > 0);
  const iterCur = activeWork?.iterCur ?? 0;
  const iterMax = activeWork?.iterMax ?? 0;
  const [inputText, setInputText] = useState('');
  const stoppingSessions = useRef(new Set<string>());
  const [banner, setBanner] = useState<{ stacks: BootstrapStack[] } | null>(null);
  const [rulesOpen, setRulesOpen] = useState(false);
  const [pluginsOpen, setPluginsOpen] = useState(false);
  const [contextOpen, setContextOpen] = useState(false);
  const [sessionUsage, setSessionUsage] = useState<{ in: number; out: number; cost: number; kind: string }>({ in: 0, out: 0, cost: 0, kind: 'realized' });
  const [allTimeMetrics, setAllTimeMetrics] = useState<MetricRow[]>([]);
  const [promptTier, setPromptTier] = useState<'MINIMAL' | 'STANDARD' | 'EXTENDED'>('STANDARD');
  // Driven solely by the active session's project (the single ProjectPicker);
  // never seeded from a stale global value, so we can't send an out-of-workspace cwd.
  const projectRoot = activeSession?.projectRoot ?? '';
  const [availableSkills, setAvailableSkills] = useState<string[]>([]);
  const [activeSkill, setActiveSkill] = useState<string>('');
  const [availablePersonas, setAvailablePersonas] = useState<PersonaInfo[]>([]);
  /* The agent serving this tab's turns. `activeAgent` is the SESSION PIN (empty
   * = not pinned); `defaultAgent` is what an unpinned turn actually lands on,
   * reported by /api/models (server-side agent_default_primary). The selector
   * shows the pin when there is one, else the default, so it always names the
   * agent you are really talking to. */
  const [defaultAgent, setDefaultAgent] = useState<string>('');
  const [lspDiag, setLspDiag] = useState<{ errors: number; warnings: number; active_servers: number } | null>(null);
  const [workflowInfo, setWorkflowInfo] = useState<WorkflowSessionInfo | null>(null);
  const [workflowLoading, setWorkflowLoading] = useState(false);
  const [workflowError, setWorkflowError] = useState<string | null>(null);
  const [workflowChanged, setWorkflowChanged] = useState(false);
  const [plugins, setPlugins] = useState<PluginInfo[]>([]);
  const [pluginLoaderAvailable, setPluginLoaderAvailable] = useState(false);
  const [pluginsLoading, setPluginsLoading] = useState(false);
  const [pluginsError, setPluginsError] = useState<string | null>(null);
  const [agents, setAgents] = useState<ModelInfo[]>([]);

  /* Channel state */
  const [channels, setChannels] = useState<ChannelInfo[]>([]);
  const [activeChannel, setActiveChannel] = useState<string | null>(loadActiveChannel);
  const [channelsOpen, setChannelsOpen] = useState(() => !!loadActiveChannel());
  const [channelMsgs, setChannelMsgs] = useState<Record<string, ChannelMessage[]>>({});
  const [unreadCounts, setUnreadCounts] = useState<Record<string, number>>({});
  const channelSseRef = useRef<EventSource | null>(null);
  const presenceSseRef = useRef<EventSource | null>(null);

  const messagesEndRef = useRef<HTMLDivElement>(null);
  const textareaRef = useRef<HTMLTextAreaElement>(null);
  const workflowUpdatedAtRef = useRef<string | null>(null);
  // Controller → originSid, so a finishing send can decrement work for the tab it
  // belonged to (not whatever tab is active when it lands).
  const activeSendAbortRefs = useRef<Map<AbortController, string>>(new Map());
  /* Per-tab send queues + drainers, keyed by aimeeSid. Each session drains
   * independently and concurrently, so a turn on one tab never blocks another
   * tab's turn (the server already multiplexes sessions: per-session pools and
   * presence locks). Sends stay serial WITHIN a session — a
   * single conversation pane can only run one turn at a time. */
  const sendQueuesRef = useRef<Map<string, QueuedChatSend[]>>(new Map());
  const sendDrainingRef = useRef<Set<string>>(new Set());
  const sendQueueVersionRef = useRef(0);
  /* Append to a session's queue, creating it on first use. */
  function pushToSendQueue(sid: string, item: QueuedChatSend): void {
    let q = sendQueuesRef.current.get(sid);
    if (!q) {
      q = [];
      sendQueuesRef.current.set(sid, q);
    }
    q.push(item);
  }
  const queueActive = working;
  const activePersonaSid = activeSession?.aimeeSid ?? '';
  const activeSessionMatched = !!activeSession;
  const attached = useRef(new Map<string, string>());
  const attaching = useRef(new Map<string, Promise<string>>());
  const attachmentMounted = useRef(false);
  const [attachmentReady, setAttachmentReady] = useState<Record<string, boolean>>({});
  const detachAttachment = useCallback((sid: string, attachId: string) => {
    void fetch('/api/chat/detach', {
      method: 'POST', keepalive: true,
      headers: { 'Content-Type': 'application/json', 'X-CSRF-Token': window._csrf || '' },
      body: JSON.stringify({ sid, attach_id: attachId }),
    }).catch(() => {});
  }, []);
  useEffect(() => {
    attachmentMounted.current = true;
    return () => {
      attachmentMounted.current = false;
      // React's development StrictMode immediately remounts effects. Keep its
      // one in-flight admission; a genuine navigation releases the surface.
      queueMicrotask(() => {
        if (attachmentMounted.current) return;
        for (const [sid, id] of attached.current) detachAttachment(sid, id);
        attached.current.clear();
      });
    };
  }, [detachAttachment]);
  const ensureAttachment = useCallback((sid: string): Promise<string> => {
    if (!sid) return Promise.reject(new Error('Conversation has no session identity'));
    const existing = attached.current.get(sid);
    if (existing) return Promise.resolve(existing);
    const pending = attaching.current.get(sid);
    if (pending) return pending;
    const request = fetch('/api/chat/attach', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json', 'X-CSRF-Token': window._csrf || '' },
      body: JSON.stringify({ sid }),
    }).then(async response => {
      if (!response.ok) throw new Error('Could not attach conversation. Please reconnect.');
      const body = await response.json() as { session_id?: unknown; attach_id?: unknown };
      if (body.session_id !== sid || typeof body.attach_id !== 'string' || !body.attach_id ||
          body.attach_id.length > 128 || /[\u0000-\u0020\u007f]/.test(body.attach_id))
        throw new Error('Invalid conversation attachment');
      const id = body.attach_id;
      if (!attachmentMounted.current || !sessionOwners.current.some(session => session.aimeeSid === sid)) {
        detachAttachment(sid, id);
        throw new Error('Conversation was closed before attachment completed');
      }
      attached.current.set(sid, id);
      setAttachmentReady(prev => ({ ...prev, [sid]: true }));
      return id;
    }).finally(() => { attaching.current.delete(sid); });
    attaching.current.set(sid, request);
    return request;
  }, [detachAttachment]);
  const invalidateAttachment = useCallback((sid: string) => {
    const old = attached.current.get(sid);
    attached.current.delete(sid);
    if (old) detachAttachment(sid, old);
    setAttachmentReady(prev => ({ ...prev, [sid]: false }));
  }, [detachAttachment]);
  useEffect(() => {
    let disposed = false;
    if (activeSessionMatched && activePersonaSid) void ensureAttachment(activePersonaSid).catch(error => {
      if (!disposed) setIRTransportErrors(prev => ({ ...prev, [activePersonaSid]: error instanceof Error ? error.message : 'Could not attach conversation' }));
    });
    return () => { disposed = true; };
  }, [activePersonaSid, activeSessionMatched, ensureAttachment, irReconnect]);
  useEffect(() => {
    for (const [sid, id] of attached.current) {
      if (sessions.some(session => session.aimeeSid === sid)) continue;
      detachAttachment(sid, id);
      attached.current.delete(sid);
      setAttachmentReady(prev => ({ ...prev, [sid]: false }));
    }
  }, [sessions, detachAttachment]);
  const activeAttached = !!attachmentReady[activePersonaSid];
  const persona = useSessionPreference(activePersonaSid, '/api/chat/persona', 'name', activeAttached);
  const primary = useSessionPreference(activePersonaSid, '/api/chat/primary', 'agent', activeAttached);
  const activePersona = persona.value;
  const activeAgent = primary.value;

  /* Auto-scroll. Instant, not smooth: this runs ~10×/s during a stream, and a
   * smooth scrollIntoView restarts an animated scroll on every call — the
   * animation never settles, so it pins the main thread/compositor for the
   * whole turn (a sustained CPU burn the re-render throttle can't touch).
   * Instant scroll is effectively free. We also skip if the user has scrolled
   * up to read back, so a live stream doesn't yank them to the bottom. */
  const atBottomRef = useRef(true);
  const handleMessagesScroll = useCallback((e: React.UIEvent<HTMLDivElement>) => {
    const el = e.currentTarget;
    atBottomRef.current = el.scrollHeight - el.scrollTop - el.clientHeight < 80;
  }, []);
  const scrollToBottom = useCallback(() => {
    if (!atBottomRef.current) return;
    messagesEndRef.current?.scrollIntoView({ behavior: 'auto', block: 'end' });
  }, []);

  // How many trailing messages the transcript currently renders. Full history
  // stays in the canonical session projection; only the visible window is mounted.
  // "Show earlier" grows the window; switching conversations resets it so a fresh
  // tab opens windowed, not expanded from a previous one.
  const [visibleCount, setVisibleCount] = useState(TRANSCRIPT_WINDOW);
  useEffect(() => { setVisibleCount(TRANSCRIPT_WINDOW); }, [activePersonaSid]);
  /* Detach every attached presence surface when the page unloads, so a closed
   * browser doesn't leak attachments until the session is closed. keepalive
   * lets the POSTs survive the unload; best-effort. */
  useEffect(() => {
    const onPageHide = (event: PageTransitionEvent) => {
      // A bfcache page remains attached; only release a discarded document.
      if (!event.persisted) for (const [sid, id] of attached.current) detachAttachment(sid, id);
    };
    window.addEventListener('pagehide', onPageHide);
    return () => window.removeEventListener('pagehide', onPageHide);
  }, [detachAttachment]);

  /* Subscribe to the active session's unified-presence event stream so the UI
   * can show when aimee is responding on another surface (CLI/TUI, another
   * tab). Only meaningful once the tab has attached (presence exists). */
  const activeAimeeSid = activeSession?.aimeeSid ?? '';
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
  }, [activeAimeeSid, activeAttached, irReconnect, updateIRReady]);
  const canonicalState = irSessions.current[activeAimeeSid];
  // Execution activity is a canonical projection, not separately copied UI state.
  // Keeping a second state/effect pair can lag a replayed running turn.
  const remoteTurnActive = !!irReady[activeAimeeSid] && !!canonicalState?.activeTurns.length;
  const hiddenCount = Math.max(0, (canonicalState?.messages.length ?? 0) - visibleCount);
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
  }, [activeAimeeSid]);

  const usage = canonicalState?.messages.slice().reverse().find(m => m.role === 'assistant')?.usage;
  const lastUsage = usage ? { in: usage.input, out: usage.output, cost: 0 } : null;
  useEffect(() => {
    scrollToBottom();
  }, [canonicalState, irReady, activeAimeeSid, scrollToBottom]);

  /* Rebuild per-sid pending/queued counts from the live send refs. Iteration
   * progress is cleared for any sid that has no more in-flight or queued work, and
   * sids with no work at all are dropped so the map only holds active sessions. */
  function recomputeWorkCounts(): void {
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
        const active = p > 0 || q > 0;
        const iterCur = active ? (prev[sid]?.iterCur ?? 0) : 0;
        const iterMax = active ? (prev[sid]?.iterMax ?? 0) : 0;
        if (!active && iterCur === 0 && iterMax === 0) continue;
        next[sid] = { pending: p, queued: q, iterCur, iterMax };
      }
      // Bail if nothing changed: this runs on every drained item, and returning a
      // fresh object each time forces a needless whole-Chat re-render.
      const pk = Object.keys(prev);
      const nk = Object.keys(next);
      if (pk.length === nk.length && pk.every(k => {
        const a = prev[k], b = next[k];
        return b && a.pending === b.pending && a.queued === b.queued &&
          a.iterCur === b.iterCur && a.iterMax === b.iterMax;
      })) return prev;
      return next;
    });
  }

  function abortActiveSends(): void {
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
  }

  useEffect(() => () => { abortActiveSends(); }, []);

  /* Bootstrap banner */
  useEffect(() => {
    const qs = projectRoot ? `?cwd=${encodeURIComponent(projectRoot)}` : '';
    fetch(`/api/chat/bootstrap-status${qs}`)
      .then(r => r.json())
      .then((bs: BootstrapStatus) => {
        if (!bs.has_rules && !loadRulesBannerDismissed(projectRoot)) {
          setBanner({ stacks: bs.stacks ?? [] });
        } else {
          setBanner(null);
          if (bs.has_rules) saveRulesBannerDismissed(false, projectRoot);
        }
      })
      .catch(() => {});
  }, [projectRoot]);

  /* The chat cwd is driven SOLELY by the active session's project (set via the
   * single ProjectPicker). It is never defaulted to the server's own cwd — that
   * is outside the webuser's workspace and the server rejects it ("project must
   * be within your workspace"). An unset project sends an empty cwd, which the
   * webchat resolves to the user's workspace root. */

  /* Load initial prompt tier from server */
  useEffect(() => {
    fetch('/api/chat/prompt-tier')
      .then(r => r.json())
      .then((d: { prompt_tier?: string }) => {
        const t = d.prompt_tier;
        if (t === 'MINIMAL' || t === 'STANDARD' || t === 'EXTENDED') setPromptTier(t);
      })
      .catch(() => {});
  }, []);

  /* Load available skills from server */
  useEffect(() => {
    fetch('/api/chat/skills')
      .then(r => r.json())
      .then((d: { skills?: string[]; active?: string }) => {
        setAvailableSkills(d.skills ?? []);
        setActiveSkill(d.active ?? '');
      })
      .catch(() => {});
  }, []);

  /* Load the persona list once (for the selector) */
  useEffect(() => {
    fetch('/api/chat/personas')
      .then(r => r.json())
      .then((d: { personas?: PersonaInfo[] }) => setAvailablePersonas(d.personas ?? []))
      .catch(() => {});
  }, []);

  const refreshPlugins = useCallback(async () => {
    setPluginsLoading(true);
    try {
      const resp = await fetch('/api/plugins');
      if (!resp.ok) {
        setPluginLoaderAvailable(false);
        setPlugins([]);
        setPluginsError(null);
        return;
      }
      const data = await resp.json() as PluginInfo[];
      setPluginLoaderAvailable(true);
      setPlugins(Array.isArray(data) ? data : []);
      setPluginsError(null);
    } catch {
      setPluginLoaderAvailable(false);
      setPlugins([]);
      setPluginsError('Failed to load plugins');
    } finally {
      setPluginsLoading(false);
    }
  }, []);

  useEffect(() => {
    void refreshPlugins();
  }, [refreshPlugins]);

  useEffect(() => {
    if (pluginsOpen) void refreshPlugins();
  }, [pluginsOpen, refreshPlugins]);

  /* Fetch channel list on mount */
  useEffect(() => {
    fetch('/api/channels')
      .then(r => r.json())
      .then((d: { channels?: ChannelInfo[] }) => setChannels(d.channels ?? []))
      .catch(() => {});
  }, []);

  useEffect(() => {
    fetch('/api/models')
      .then(r => r.json())
      .then((d: { models?: ModelInfo[]; agents?: ModelInfo[]; default_agent?: string }) => {
        setAgents(d.models ?? d.agents ?? []);
        setDefaultAgent(d.default_agent ?? '');
      })
      .catch(() => {});
  }, []);

  useEffect(() => {
    fetch('/api/metrics')
      .then(r => r.json())
      .then((d: MetricRow[]) => { if (Array.isArray(d)) setAllTimeMetrics(d); })
      .catch(() => {});
  }, []);

  useEffect(() => {
    setSessionUsage({ in: 0, out: 0, cost: 0, kind: 'realized' });
  }, [activeAimeeSid]);

  /* Persist active channel to localStorage */
  useEffect(() => { saveActiveChannel(activeChannel); }, [activeChannel]);

  /* SSE subscription for active channel */
  useEffect(() => {
    if (channelSseRef.current) { channelSseRef.current.close(); channelSseRef.current = null; }
    if (!activeChannel) return;

    let disposed = false;
    const abort = new AbortController();
    const refresh = () => {
      void fetch(`/api/channels/${encodeURIComponent(activeChannel)}/messages`, { signal: abort.signal })
        .then(r => { if (!r.ok) throw new Error('Channel history unavailable'); return r.json(); })
        .then((d: { messages?: ChannelMessage[] }) => {
          if (disposed) return;
          setChannelMsgs(prev => ({ ...prev, [activeChannel]: mergeChannelMessages(d.messages ?? [], prev[activeChannel] ?? []) }));
          setUnreadCounts(prev => ({ ...prev, [activeChannel]: 0 }));
        }).catch(() => {});
    };
    const es = new EventSource(`/api/channels/${encodeURIComponent(activeChannel)}/events`);
    channelSseRef.current = es;
    // Refresh after every successful connection, including reconnects. Merge
    // the snapshot with live arrivals instead of replacing the live timeline.
    es.addEventListener('open', refresh);
    refresh();
    es.addEventListener('message', (ev: MessageEvent<string>) => {
      if (disposed) return;
      try {
        const msg = JSON.parse(ev.data) as ChannelMessage;
        if (typeof msg.sender !== 'string') return;
        setChannelMsgs(prev => ({ ...prev, [activeChannel]: mergeChannelMessages(prev[activeChannel] ?? [], [msg]) }));
      } catch { /* ignore malformed frames */ }
    });
    return () => { disposed = true; abort.abort(); es.close(); channelSseRef.current = null; };
  }, [activeChannel]); // eslint-disable-line react-hooks/exhaustive-deps

  function selectChannel(name: string): void {
    abortActiveSends();
    setActiveChannel(name);
    setChannelsOpen(false);
    setUnreadCounts(prev => ({ ...prev, [name]: 0 }));
    /* Ensure channel exists in message map */
    setChannelMsgs(prev => prev[name] ? prev : { ...prev, [name]: [] });
  }

  async function createChannel(name: string): Promise<void> {
    try {
      await fetch('/api/channels', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json', 'X-CSRF-Token': window._csrf || '' },
        body: JSON.stringify({ name }),
      });
      const d = await fetch('/api/channels').then(r => r.json()) as { channels?: ChannelInfo[] };
      setChannels(d.channels ?? []);
      selectChannel(name);
    } catch { /* ignore */ }
  }

  async function sendChannelMessage(text: string): Promise<void> {
    if (!activeChannel) return;
    try {
      await fetch(`/api/channels/${encodeURIComponent(activeChannel)}/messages`, {
        method: 'POST',
        headers: { 'Content-Type': 'application/json', 'X-CSRF-Token': window._csrf || '' },
        body: JSON.stringify({ message: { role: 'user', blocks: [{ type: 'text', text }] } satisfies Message }),
      });
    } catch { /* ignore */ }
  }

  async function changePromptTier(tier: 'MINIMAL' | 'STANDARD' | 'EXTENDED') {
    try {
      await fetch('/api/chat/prompt-tier', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json', 'X-CSRF-Token': window._csrf || '' },
        body: JSON.stringify({ tier }),
      });
      setPromptTier(tier);
    } catch { /* ignore */ }
  }

  async function changeSkill(skill: string) {
    try {
      await fetch('/api/chat/skill', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json', 'X-CSRF-Token': window._csrf || '' },
        body: JSON.stringify({ skill }),
      });
      setActiveSkill(skill);
    } catch { /* ignore */ }
  }

  async function togglePlugin(name: string) {
    try {
      const resp = await fetch(`/api/plugins/${encodeURIComponent(name)}/toggle`, {
        method: 'POST',
        headers: { 'X-CSRF-Token': window._csrf || '' },
      });
      const data = await resp.json() as PluginInfo & { error?: string };
      if (!resp.ok || data.error) {
        setPluginsError(data.error ?? 'Toggle failed');
        return;
      }
      setPlugins(prev => prev.map(plugin => plugin.name === data.name ? data : plugin));
      setPluginsError(null);
    } catch {
      setPluginsError('Failed to toggle plugin');
    }
  }

  const workflowChannel = ((activeSession?.workflowChannel ?? '').trim()
    || (activeSession?.name ?? '').trim()
    || 'general');

  const refreshWorkflow = useCallback(async () => {
    const channel = workflowChannel.trim();
    if (!channel) {
      setWorkflowInfo(null);
      setWorkflowError(null);
      setWorkflowLoading(false);
      workflowUpdatedAtRef.current = null;
      return;
    }

    setWorkflowLoading(true);
    try {
      const resp = await fetch(`/api/sessions/workflows/channel/${encodeURIComponent(channel)}`);
      if (resp.status === 404) {
        setWorkflowInfo(null);
        setWorkflowError(null);
        workflowUpdatedAtRef.current = null;
        return;
      }
      if (resp.status === 502 || resp.status === 503 || resp.status === 504) {
        setWorkflowInfo(null);
        setWorkflowError(null);
        workflowUpdatedAtRef.current = null;
        return;
      }
      if (!resp.ok) {
        const text = await resp.text();
        let msg = `Workflow state unavailable (${resp.status})`;
        try {
          const parsed = JSON.parse(text) as { error?: string };
          if (parsed.error) msg = parsed.error;
        } catch { /* ignore */ }
        setWorkflowInfo(null);
        setWorkflowError(msg);
        return;
      }
      const data = await resp.json() as WorkflowSessionInfo & { error?: string };
      if (data.error) {
        if (data.error.includes('not found')) {
          setWorkflowInfo(null);
          setWorkflowError(null);
          workflowUpdatedAtRef.current = null;
        } else {
          setWorkflowInfo(null);
          setWorkflowError(data.error);
        }
        return;
      }

      if (workflowUpdatedAtRef.current && workflowUpdatedAtRef.current !== data.updated_at) {
        setWorkflowChanged(true);
      }
      workflowUpdatedAtRef.current = data.updated_at;
      setWorkflowInfo(data);
      setWorkflowError(null);
    } catch {
      setWorkflowInfo(null);
      setWorkflowError(null);
      workflowUpdatedAtRef.current = null;
    } finally {
      setWorkflowLoading(false);
    }
  }, [workflowChannel]);

  useEffect(() => {
    void refreshWorkflow();
  }, [refreshWorkflow]);

  useEffect(() => {
    if (!workflowChanged) return;
    const timer = window.setTimeout(() => setWorkflowChanged(false), 4000);
    return () => window.clearTimeout(timer);
  }, [workflowChanged]);

  useEffect(() => {
    const timer = window.setInterval(() => {
      void refreshWorkflow();
    }, 10000);
    return () => window.clearInterval(timer);
  }, [refreshWorkflow]);

  function setCurrentWorkflowChannel(value: string) {
    if (activeSession) patchSession(activeSession.id, { workflowChannel: value });
  }


  /* Explicitly clear this conversation by minting a new canonical session.
   * Provider cache adoption remains owned by the server, never the browser. */
  function clearChat() {
    const nextAimeeSid = newAimeeSessionId();
    if (activeSession) patchSession(activeSession.id, {
      claudeSid: '', aimeeSid: nextAimeeSid, attachId: '',
    });
  }

  async function pauseWorkflow() {
    if (!workflowInfo) return;
    try {
      await fetch(`/api/sessions/workflows/${workflowInfo.id}/pause`, {
        method: 'POST',
        headers: {
          'Content-Type': 'application/json',
          'X-CSRF-Token': window._csrf || '',
        },
        body: JSON.stringify({ reason: `Paused from webchat channel ${workflowChannel}` }),
      });
      await refreshWorkflow();
    } catch { /* ignore */ }
  }

  /* Generate .aimee-rules */
  async function generateRules() {
    try {
      const r = await fetch('/api/chat/init-rules', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json', 'X-CSRF-Token': window._csrf || '' },
        body: JSON.stringify({ cwd: projectRoot }),
      });
      const d = await r.json() as { ok?: boolean; status?: string; created?: boolean };
      if (r.ok && (d.ok || d.status === 'ok')) {
        saveRulesBannerDismissed(false, projectRoot);
        setBanner(null);
        setRulesStatus(d.created ? 'Created .aimee-rules.' : '.aimee-rules already exists.');
        return;
      }
      setRulesStatus('Failed to create .aimee-rules.');
    } catch {
      setRulesStatus('Failed to create .aimee-rules.');
    }
  }

  function dismissRulesBanner() {
    saveRulesBannerDismissed(true, projectRoot);
    setBanner(null);
  }

  /* Send message */
  async function sendMessage() {
    const text = inputText.trim();
    if (!text || primary.pending || persona.pending) return;

    // A new message during a turn explicitly stops that exact canonical turn.
    // The browser submits the new text only after its terminal is replayed.
    const owner = activeSession;
    const sid = owner?.aimeeSid ?? '';
    if (!owner || !activeSessionMatched || !sid || activeContextSid.current !== sid || !irReadyRef.current[sid] || failedHistory.current.has(sid)) return;
    const origin: QueuedChatSend = { message: { role: 'user', blocks: [{ type: 'text', text }] }, sessionId: owner.id, originSid: sid, projectRoot: owner.projectRoot,
      version: sendQueueVersionRef.current, historyVersion: historyGeneration.current.get(sid) ?? 0 };
    if (retainedSendDrafts[sid] === text) setRetainedSendDrafts(prev => { const next = { ...prev }; delete next[sid]; return next; });
    let clientInflight = false;
    activeSendAbortRefs.current.forEach(s => { if (s === sid) clientInflight = true; });
    if (sid && (clientInflight || (!!irReady[sid] && !!irSessions.current[sid]?.activeTurns.length))) {
      atBottomRef.current = true;
      // The eventual admitted user message comes from the canonical session log.
      void steerInterrupt(origin);
      return;
    }

    setInputText('');
    enqueueChatMessage(origin);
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
      const resp = await fetch('/api/chat/cancel', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json', 'X-CSRF-Token': window._csrf || '' },
        body: JSON.stringify({ session_id: sid, turn_id: turnId }),
      });
      if (resp.status === 401) { window.location.href = '/login'; return; }
      if (!resp.ok) throw new Error('Could not stop the selected turn. Your message is retained.');
      const reply = await resp.json() as { status?: string; session_id?: string; turn_id?: string; disposition?: string; terminal_sequence?: string };
      if (reply.status !== 'ok' || reply.session_id !== sid || reply.turn_id !== turnId ||
          !['stopping', 'cancelled'].includes(reply.disposition ?? '') ||
          (reply.disposition === 'cancelled' && (typeof reply.terminal_sequence !== 'string' || !/^[1-9][0-9]*$/.test(reply.terminal_sequence))))
        throw new Error('Cancellation was not confirmed for this turn. Your message is retained.');
      const deadline = Date.now() + 30000;
      while (!irSessions.current[sid]?.terminalSources[turnId]) {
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
      setInputText(current => current.trim() === text ? '' : current);
      pushToSendQueue(sid, origin);
      recomputeWorkCounts();
      void drainSendQueue(sid);
    } catch (error) {
      setRetainedSendDrafts(prev => ({ ...prev, [sid]: prev[sid] && prev[sid] !== text ? `${prev[sid]}\n\n${text}` : text }));
      setSendErrors(prev => ({ ...prev, [sid]: error instanceof Error ? error.message : 'Could not stop this turn. Your message is retained.' }));
    } finally { stoppingSessions.current.delete(sid); }
  }

  function enqueueChatMessage(origin: QueuedChatSend) {
    const { originSid } = origin;
    atBottomRef.current = true;
    pushToSendQueue(originSid, origin);
    recomputeWorkCounts();
    void drainSendQueue(originSid);
  }

  /* Drain one session's queue. A drainer runs per aimeeSid: at most one per
   * session (so a session's turns stay ordered), but different sessions drain
   * concurrently — sending on one tab never waits on another tab's turn. */
  async function drainSendQueue(sid: string) {
    /* No `!sid` early-return: an empty key is a valid (degenerate) bucket, and
     * bailing here would strand a queued item forever (work spinner stuck on).
     * `aimeeSid` is always assigned (normalizeTab), so '' is not expected — but
     * if it ever occurs the message still drains rather than wedging. */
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
        /* Prune the now-empty queue so the map doesn't accumulate one empty
         * array per ever-used session across long-lived tab churn. */
        sendQueuesRef.current.delete(sid);
      }
    }
  }

  async function sendQueuedMessage(item: QueuedChatSend) {
    const text = item.message.blocks.map(block => block.text ?? '').join('');
    if (item.version !== sendQueueVersionRef.current) return;

    // Bind this turn to the tab it was ENQUEUED from (captured at enqueue), not
    // whatever tab is active now — the user may have switched tabs while the queue
    // drained. This keeps the stream, the busy indicator and out-of-band SSE events
    // (the provider `session` id in particular) on the originating tab.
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
      const resp = await fetch('/api/chat/send', {
        method: 'POST',
        signal: controller.signal,
        headers: {
          'Content-Type': 'application/json',
          'X-CSRF-Token': window._csrf || '',
        },
        body: JSON.stringify({
          message: item.message,
          aimee_session_id: aimeeSid,
          original_input_operation_uuid: item.operationUUID,
          attach_id: attachId,
          cwd: item.projectRoot,
        }),
      });

      if (resp.status === 401) {
        window.location.href = '/login';
        return;
      }
      if (!resp.ok || !resp.body) {
        const text = await resp.text();
        let msg = text || `HTTP ${resp.status}`;
        try {
          const parsed = JSON.parse(text) as { error?: string; message?: string };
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
            evtType = null;
          }
        }
        return true;
      };

      while (true) {
        const { done, value } = await reader.read();
        if (done) {
          buf += decoder.decode();
          if (!processSseBuffer(true)) return;
          break;
        }
        if (controller.signal.aborted || !activeSendAbortRefs.current.has(controller)) return;
        buf += decoder.decode(value, { stream: true });
        if (!processSseBuffer(false)) return;
      }
    } catch (e) {
      // A rejected admission is definitely unsent; once fetch starts its outcome
      // may be ambiguous, so never restore or automatically retry that request.
      if (!dispatchStarted && item.version === sendQueueVersionRef.current) {
        setRetainedSendDrafts(prev => ({ ...prev, [aimeeSid]: prev[aimeeSid] && prev[aimeeSid] !== text ? `${prev[aimeeSid]}\n\n${text}` : text }));
        if (activeContextSid.current === aimeeSid) setInputText(current => current || text);
      }
      if (isAbortError(e)) return;
      const errMsg = e instanceof Error ? e.message : 'Unknown error';
      setSendErrors(prev => ({ ...prev, [aimeeSid]: errMsg }));
    } finally {
      // The durable IR log owns the transcript; keep local tab metadata current.
      fetch('/api/lsp/diagnostics/summary').then(r => r.json()).then((d: { errors: number; warnings: number; active_servers: number }) => {
        setLspDiag(d.active_servers > 0 ? d : null);
      }).catch(() => {});
      activeSendAbortRefs.current.delete(controller);
      recomputeWorkCounts(); // clears this sid's busy/iteration once it has no work left
      textareaRef.current?.focus();
    }
  }

  function handleKeyDown(e: React.KeyboardEvent<HTMLTextAreaElement>) {
    if (e.key === 'Enter' && !e.shiftKey) {
      e.preventDefault();
      sendMessage();
    }
  }

  return (
    <div className="chat-shell" style={{
      display: 'flex', flexDirection: 'column', height: '100%',
      overflow: 'hidden', background: tokens.surface,
    }}>
      {/* The project belongs to the active SESSION (top tab); picking one here
          binds it to this session, and the agent runs with it as cwd. A Clear
          button resets this conversation (fresh provider session). */}
      {/* Reserve the tutorial launcher's top-right corner. Without this padding,
          its absolute "?" button sits directly over Clear and steals clicks. */}
      <div className="chat-session-toolbar" style={{ display: 'flex', alignItems: 'center', gap: 8, paddingRight: 48, boxSizing: 'border-box' }}>
        <div style={{ flex: 1, minWidth: 0 }}>
          <ProjectPicker
            key={activeSession?.id}
            value={activeSession?.projectRoot ?? ''}
            onChange={sel => {
              const r = sel ? `${sel.root}/${sel.project}` : '';
              if (activeSession) patchSession(activeSession.id, { projectRoot: r, projectName: sel?.project ?? '' });
            }}
          />
        </div>
        <Button size="md" aria-expanded={channelsOpen} aria-controls="chat-channels"
          onClick={() => setChannelsOpen(open => !open)}>Channels{channels.length ? ` (${channels.length})` : ''}</Button>
        <Button
          variant="default"
          size="md"
          onClick={clearChat}
          title="Clear this conversation and start a fresh session"
          style={{ flexShrink: 0 }}
        >
          Clear
        </Button>
      </div>

      {/* Main content area: channel sidebar + chat + optional rules panel */}
      <div style={{ display: 'flex', flex: 1, overflow: 'hidden', position: 'relative' }}>
        {/* Channel sidebar */}
        {channelsOpen && <aside id="chat-channels" className="chat-channels" aria-label="Channels">
        <ChannelSidebar
          channels={channels}
          activeChannel={activeChannel}
          unreadCounts={unreadCounts}
          onSelect={selectChannel}
          onDeselect={() => setActiveChannel(null)}
          onCreateChannel={name => { void createChannel(name); }}
        /></aside>}

        {/* Chat column — shows channel view when a channel is active */}
        <div className="chat-column" style={{ flex: 1, minWidth: 0, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>

        {activeChannel ? (
          <ChannelView
            channelName={activeChannel}
            messages={channelMsgs[activeChannel] ?? []}
            agents={agents}
            onSend={text => { void sendChannelMessage(text); }}
          />
        ) : (<>

      <details className="chat-workflow" open={workflowInfo ? true : undefined}>
      <summary>{workflowInfo ? `Workflow · ${workflowInfo.status}` : 'Workflow options'}</summary>
      <WorkflowStatusCard
        channel={workflowChannel}
        session={workflowInfo}
        loading={workflowLoading}
        error={workflowError}
        changed={workflowChanged}
        onChannelChange={setCurrentWorkflowChannel}
        onRefresh={() => { void refreshWorkflow(); }}
        onPause={() => { void pauseWorkflow(); }}
      /></details>

      {/* Bootstrap banner */}
      {banner && (
        <BootstrapBanner
          stacks={banner.stacks}
          onGenerate={generateRules}
          onDismiss={dismissRulesBanner}
        />
      )}

      {rulesStatus && <p role="status">{rulesStatus}</p>}
      {activeSessionMatched && !!activeSession?.messages.length && <details aria-label="Legacy transcript archive">
        <summary>Legacy transcript archive (not model history)</summary>
        <p>This read-only archive is separate from the canonical conversation and is not sent to models.</p>
        {activeSession!.messages.map((message, index) => <div key={index}>
          <strong>{message.role}</strong><pre style={{ whiteSpace: 'pre-wrap', overflowWrap: 'anywhere' }}>{message.text}</pre>
        </div>)}
      </details>}

      {/* Messages */}
      <div
        className="chat-messages" role="log" aria-label="Conversation" aria-live="off"
        onScroll={handleMessagesScroll}
        style={{
          flex: 1, overflowY: 'auto', padding: '16px',
          display: 'flex', flexDirection: 'column', gap: '12px',
        }}
      >
        {hiddenCount > 0 && (
          <Button
            variant="default"
            size="sm"
            onClick={() => setVisibleCount(c => c + TRANSCRIPT_WINDOW_STEP)}
            style={{ alignSelf: 'center', margin: '0 0 4px', borderRadius: '12px' }}
          >
            Show earlier messages ({hiddenCount})
          </Button>
        )}
        <IRTranscript state={canonicalState ?? emptySession(activeAimeeSid)} onReply={replyControl}
          controlsReady={!!irReady[activeAimeeSid]} messageLimit={visibleCount}
          pendingReplies={pendingReplies[activeAimeeSid]} pendingRepliesBySession={pendingReplies} />
        {(sendErrors[activeAimeeSid] || irTransportErrors[activeAimeeSid]) ? <div role="alert">
          {sendErrors[activeAimeeSid] || irTransportErrors[activeAimeeSid]}{' '}
          <button type="button" onClick={() => {
            invalidateAttachment(activeAimeeSid);
            setSendErrors(prev => ({ ...prev, [activeAimeeSid]: '' }));
            setIRTransportErrors(prev => ({ ...prev, [activeAimeeSid]: '' }));
            irPending.current[activeAimeeSid] = new Map();
            updateIRReady(activeAimeeSid, false);
            setIRReconnect(value => value + 1);
          }}>Reconnect conversation</button>
        </div> : !irReady[activeAimeeSid] && <p role="status">Synchronizing conversation…</p>}
        {working && <div style={{ alignSelf: 'flex-start' }}><TypingIndicator /></div>}
        {remoteTurnActive && !working && (
          <div style={{
            alignSelf: 'flex-start', maxWidth: '85%', padding: '6px 10px',
            background: tokens.borderLight, border: `1px solid ${tokens.borderMedium}`,
            borderRadius: '10px', color: tokens.textFaint, fontSize: '11px', fontFamily: 'system-ui',
          }}>
            <div>● aimee is active on another surface…</div>

          </div>
        )}
        {iterCur > 0 && (
          <div style={{
            alignSelf: 'flex-start', padding: '2px 8px', background: tokens.borderLight,
            border: `1px solid ${tokens.borderMedium}`, borderRadius: '10px', color: tokens.textFaint,
            fontSize: '11px', fontFamily: 'system-ui',
          }}>
            Turn {iterCur}/{iterMax}
          </div>
        )}
        <div ref={messagesEndRef} />
      </div>

      {/* Usage status bar */}
      {(lastUsage || lspDiag) && (
        <div style={{
          padding: '2px 16px', background: tokens.surfaceAlt,
          borderTop: `1px solid ${tokens.borderLight}`,
          fontSize: '11px', color: tokens.textHint, flexShrink: 0,
          fontFamily: 'system-ui', display: 'flex', alignItems: 'center', gap: '8px',
        }}>
          {lastUsage && (
            <span>
              {lastUsage.in} in / {lastUsage.out} out
              {lastUsage.cost > 0 && ` | ~$${lastUsage.cost.toFixed(4)}`}
            </span>
          )}
          {lspDiag && (lspDiag.errors > 0 || lspDiag.warnings > 0) && (
            <span style={{ display: 'inline-flex', alignItems: 'center', gap: '4px' }}>
              {lastUsage && <span style={{ color: tokens.borderLight }}>|</span>}
              {lspDiag.errors > 0 && (
                <span style={{
                  padding: '1px 5px', borderRadius: '8px', fontSize: '10px',
                  background: 'var(--sg-danger-bg)', color: 'var(--sg-danger-light)', border: '1px solid var(--sg-danger-bg)',
                }} title="LSP errors">
                  ✕ {lspDiag.errors}
                </span>
              )}
              {lspDiag.warnings > 0 && (
                <span style={{
                  padding: '1px 5px', borderRadius: '8px', fontSize: '10px',
                  background: 'var(--sg-warning-bg)', color: 'var(--sg-warning)', border: '1px solid var(--sg-warning-bg)',
                }} title="LSP warnings">
                  ⚠ {lspDiag.warnings}
                </span>
              )}
            </span>
          )}
        </div>
      )}

      {activeSessionMatched && retainedSendDrafts[activeAimeeSid] && retainedSendDrafts[activeAimeeSid] !== inputText && <aside role="status" style={{ padding: '8px 16px', flexShrink: 0, minWidth: 0, maxHeight: 160, overflowY: 'auto', borderTop: `1px solid ${tokens.borderLight}` }}>
        <span>Unsent message retained for this conversation.</span>
        <details><summary>View unsent message</summary><pre style={{ maxHeight: 96, overflow: 'auto', whiteSpace: 'pre-wrap', overflowWrap: 'anywhere' }}>{retainedSendDrafts[activeAimeeSid]}</pre></details>
        <button type="button" onClick={() => {
          const text = retainedSendDrafts[activeAimeeSid];
          setInputText(current => current ? `${text}\n\n${current}` : text);
          setRetainedSendDrafts(prev => { const next = { ...prev }; delete next[activeAimeeSid]; return next; });
        }}>Restore unsent message</button>
      </aside>}

      {/* Prompt tier selector */}
      <div role="group" aria-label="Session preferences" style={{
        padding: '4px 16px', background: tokens.surfaceAlt,
        borderTop: `1px solid ${tokens.borderLight}`,
        display: 'flex', flexWrap: 'wrap', alignItems: 'center', gap: '6px 12px', flexShrink: 0,
      }}>
        {/* The project is set in ONE place — the session ProjectPicker at the top
            of the chat (bound to the active session). No per-prompt project
            selector here. */}
        <div style={{ display: 'flex', alignItems: 'center', gap: '6px', flexShrink: 0 }}>
          <span
            style={{ fontSize: '11px', color: tokens.textFaint, fontFamily: 'system-ui' }}
            title="How much context Aimee assembles for this turn: Minimal is fastest and cheapest, Extended packs in the most background."
          >
            Prompt:
          </span>
          <Tabs
            size="sm"
            ariaLabel="Prompt tier"
            value={promptTier}
            onChange={(v) => changePromptTier(v as 'MINIMAL' | 'STANDARD' | 'EXTENDED')}
            options={(['MINIMAL', 'STANDARD', 'EXTENDED'] as const).map(tier => ({
              value: tier,
              label: tier.charAt(0) + tier.slice(1).toLowerCase(),
            }))}
          />
        </div>
        {availableSkills.length > 0 && (
          <div style={{ display: 'flex', alignItems: 'center', gap: '6px', minWidth: 0, maxWidth: '100%' }}>
            <span style={{ fontSize: '11px', color: tokens.textFaint, fontFamily: 'system-ui', flexShrink: 0 }}>
              Skill:
            </span>
            <select
              aria-label="Skill"
              value={activeSkill}
              onChange={e => changeSkill(e.target.value)}
              title="Load a packaged skill for this session — its instructions steer how Aimee handles the turn. None runs the default behaviour."
              style={{
                fontSize: '11px', fontFamily: 'system-ui', minWidth: 0, maxWidth: '100%',
                background: activeSkill ? tokens.primary : tokens.surface,
                color: activeSkill ? tokens.surface : tokens.textFaint,
                border: `1px solid ${activeSkill ? tokens.primary : tokens.borderLight}`,
                borderRadius: '10px', cursor: 'pointer', padding: '2px 6px',
                outline: 'none',
              }}
            >
              <option value="">None</option>
              {availableSkills.map(s => (
                <option key={s} value={s}>{s}</option>
              ))}
            </select>
          </div>
        )}
        {agents.length > 0 && (
          <div style={{ display: 'flex', alignItems: 'center', gap: '6px', minWidth: 0, maxWidth: '100%' }}>
            <span style={{ fontSize: '11px', color: tokens.textFaint, fontFamily: 'system-ui', flexShrink: 0 }}>
              Agent:
            </span>
            <select
              value={primary.known ? activeAgent || defaultAgent : ''}
              onChange={e => primary.change(e.target.value)}
              aria-label="Agent" aria-busy={primary.pending} disabled={!activeAttached}
              title={activeAgent
                ? 'The agent serving this tab (pinned for this session)'
                : `Following the configured primary${defaultAgent ? ` (${defaultAgent})` : ''} — pick one to pin it for this session`}
              style={{
                fontSize: '11px', fontFamily: 'system-ui', minWidth: 0, maxWidth: '100%',
                // Unpinned (following the default) reads as the muted state, the
                // same way an unset persona does.
                background: activeAgent ? tokens.primary : tokens.surface,
                color: activeAgent ? tokens.surface : tokens.textFaint,
                border: `1px solid ${activeAgent ? tokens.primary : tokens.borderLight}`,
                borderRadius: '10px', cursor: 'pointer', padding: '2px 6px',
                outline: 'none',
              }}
            >
              {!primary.known && <option value="" disabled>{primary.error ? 'Agent unavailable' : 'Loading agent…'}</option>}
              {primary.known && !agents.some(a => a.name === (activeAgent || defaultAgent)) &&
                <option value={activeAgent || defaultAgent} disabled>{activeAgent || defaultAgent ? `${activeAgent || defaultAgent} (not in current catalog)` : 'Configured primary'}</option>}
              {agents.map(a => (
                <option key={a.name} value={a.name}>
                  {a.name}{a.name === defaultAgent ? ' (primary)' : ''}
                </option>
              ))}
            </select>
          </div>
        )}
        {availablePersonas.length > 0 && (
          <div style={{ display: 'flex', alignItems: 'center', gap: '6px', minWidth: 0, maxWidth: '100%' }}>
            <span style={{ fontSize: '11px', color: tokens.textFaint, fontFamily: 'system-ui', flexShrink: 0 }}>
              Persona:
            </span>
            <select
              value={persona.known ? activePersona : ''}
              onChange={e => persona.change(e.target.value)}
              aria-label="Persona" aria-busy={persona.pending} disabled={!activeAttached}
              title="Steers Aimee's role and delegate policy for this session"
              style={{
                fontSize: '11px', fontFamily: 'system-ui', minWidth: 0, maxWidth: '100%',
                background: activePersona ? tokens.primary : tokens.surface,
                color: activePersona ? tokens.surface : tokens.textFaint,
                border: `1px solid ${activePersona ? tokens.primary : tokens.borderLight}`,
                borderRadius: '10px', cursor: 'pointer', padding: '2px 6px',
                outline: 'none',
              }}
            >
              {!persona.known && <option value="" disabled>{persona.error ? 'Persona unavailable' : 'Loading persona…'}</option>}
              {persona.known && !availablePersonas.some(p => p.name === activePersona) &&
                <option value={activePersona} disabled>{activePersona ? `${activePersona} (not in current catalog)` : 'Session default'}</option>}
              {availablePersonas.map(p => (
                <option key={p.name} value={p.name} title={p.description}>{p.name}</option>
              ))}
            </select>
          </div>
        )}
      </div>
      {(primary.error || persona.error) && <p role="alert">{primary.error || persona.error}</p>}
      {(primary.pending || persona.pending) && <p role="status">Saving session selection…</p>}

      {/* Input area */}
      <div style={{
        padding: '12px 16px', background: tokens.surfaceAlt, borderTop: `1px solid ${tokens.border}`,
        display: 'flex', gap: '8px', flexShrink: 0,
      }}>
        <AutoGrowTextarea
          ref={textareaRef}
          value={inputText}
          onChange={setInputText}
          onKeyDown={handleKeyDown}
          maxHeight={200}
          placeholder={(working || remoteTurnActive)
            ? 'Steer the running turn…'
            : 'Type a message…'}
          title="Shift+Enter for newline"
          style={{ flex: 1, minHeight: '44px' }}
          onFocus={e => (e.target.style.borderColor = tokens.primary)}
          onBlur={e => (e.target.style.borderColor = tokens.borderMedium)}
          autoFocus
        />
        {/* A turn in flight for the active tab (local or a server/foreign turn)
            means sending will interrupt-and-steer; show the spinner + "Steer" and
            keep aria-busy aligned so the announced and visible state agree. */}
        {(() => {
          const steering = working || remoteTurnActive;
          const busy = queueActive || steering;
          const label = steering ? 'Steer' : 'Send';
          return (
            <Button
              variant="primary"
              busy={busy}
              disabled={primary.pending || persona.pending || !activeSessionMatched || !irReady[activeAimeeSid] || failedHistory.current.has(activeAimeeSid)}
              onClick={sendMessage}
              title={steering ? 'Interrupt the running turn and continue with this message' : 'Send'}
              style={{
                padding: '10px 12px', minHeight: 44, alignSelf: 'flex-end', flexShrink: 0, background: tokens.primary,
                color: tokens.surface, border: 'none', borderRadius: '6px',
                cursor: 'pointer', fontSize: '14px', whiteSpace: 'nowrap',
              }}
            >
              {busy ? (
                <span style={{ display: 'inline-flex', alignItems: 'center', gap: '8px' }}>
                  <span className="chat-send-spinner" aria-hidden="true" />
                  {label}
                </span>
              ) : label}
            </Button>
          );
        })()}
      </div>

        </>)}{/* end chat/channel conditional */}
        </div>{/* end chat column */}

        <ContextPanel
          open={contextOpen}
          onToggle={() => { setContextOpen(o => !o); setPluginsOpen(false); setRulesOpen(false); }}
          sessionUsage={sessionUsage}
          sessionId={activeAimeeSid}
          msgCount={canonicalState?.messages.filter(m => m.role === 'user').length ?? 0}
          metrics={allTimeMetrics}
        />

        {pluginLoaderAvailable && <PluginsPanel
          open={pluginsOpen}
          plugins={plugins}
          loading={pluginsLoading}
          error={pluginsError}
          onToggle={() => { setPluginsOpen(o => !o); setRulesOpen(false); setContextOpen(false); }}
          onRefresh={() => { void refreshPlugins(); }}
          onPluginToggle={name => { void togglePlugin(name); }}
        />}

        {/* Rules sidebar */}
        <RulesPanel open={rulesOpen} onToggle={() => { setRulesOpen(o => !o); setPluginsOpen(false); setContextOpen(false); }} />
      </div>{/* end main content row */}
    </div>
  );
}
