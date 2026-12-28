import './chat.css';
import { useEffect, useMemo, useRef, useState, useCallback } from 'react';
import { Button, Tabs, TypingIndicator, tokens } from '@rakuensoftware/smoothgui';
import { apiFetch } from '../api/client';
import { BootstrapBanner } from './chat/ChatPrimitives';
import ChatComposer, { type ChatComposerHandle } from './chat/ChatComposer';
import { useSessionPreference } from './chat/useSessionPreference';
import { usePresenceAttachment } from './chat/usePresenceAttachment';
import { useIRSessionStream } from './chat/useIRSessionStream';
import { useChatSendQueue } from './chat/useChatSendQueue';
import { useChannels } from './chat/useChannels';
import { useWorkflowStatus } from './chat/useWorkflowStatus';
import SessionProjectPicker from '../components/SessionProjectPicker';
import { useSessions } from '../SessionContext';
import IRTranscript from '../ir/Transcript';
import type { SessionState } from '../ir/session';
import type { ChannelMessage } from './chat/channelMessages';
import {
  ChannelSidebar,
  ChannelView,
  ContextPanel,
  PluginsPanel,
  RulesPanel,
  TRANSCRIPT_WINDOW,
  TRANSCRIPT_WINDOW_STEP,
  WorkflowStatusCard,
  loadRulesBannerDismissed,
  newAimeeSessionId,
  saveRulesBannerDismissed,
  type BootstrapStack,
  type BootstrapStatus,
  type MetricRow,
  type ModelInfo,
  type PersonaInfo,
  type PluginInfo,
} from './chat/ChatSidePanels';

/* ---- Main Chat component ---- */

const EMPTY_CHANNEL_MSGS: ChannelMessage[] = [];

const PROMPT_TIER_OPTIONS = (['MINIMAL', 'STANDARD', 'EXTENDED'] as const).map(tier => ({
  value: tier,
  label: tier.charAt(0) + tier.slice(1).toLowerCase(),
}));

export default function Chat() {
  const { sessions, active: activeSession, patchSession } = useSessions();
  const activeContextSid = useRef(activeSession?.aimeeSid ?? '');
  activeContextSid.current = activeSession?.aimeeSid ?? '';
  const sessionOwners = useRef(sessions);
  sessionOwners.current = sessions;

  const activePersonaSid = activeSession?.aimeeSid ?? '';
  const activeAimeeSid = activePersonaSid;
  const activeSessionMatched = !!activeSession;
  const projectRoot = activeSession?.projectRoot ?? '';

  const [irReconnect, setIRReconnect] = useState(0);
  const [rulesStatus, setRulesStatus] = useState('');
  const [banner, setBanner] = useState<{ stacks: BootstrapStack[] } | null>(null);
  const [rulesOpen, setRulesOpen] = useState(false);
  const [pluginsOpen, setPluginsOpen] = useState(false);
  const [contextOpen, setContextOpen] = useState(false);
  const [allTimeMetrics, setAllTimeMetrics] = useState<MetricRow[]>([]);
  const [promptTier, setPromptTier] = useState<'MINIMAL' | 'STANDARD' | 'EXTENDED'>('STANDARD');
  const [availableSkills, setAvailableSkills] = useState<string[]>([]);
  const [activeSkill, setActiveSkill] = useState<string>('');
  const [availablePersonas, setAvailablePersonas] = useState<PersonaInfo[]>([]);
  const [defaultAgent, setDefaultAgent] = useState<string>('');
  const [lspDiag, setLspDiag] = useState<{ errors: number; warnings: number; active_servers: number } | null>(null);
  const [plugins, setPlugins] = useState<PluginInfo[]>([]);
  const [pluginLoaderAvailable, setPluginLoaderAvailable] = useState(false);
  const [pluginsLoading, setPluginsLoading] = useState(false);
  const [pluginsError, setPluginsError] = useState<string | null>(null);
  const [agents, setAgents] = useState<ModelInfo[]>([]);

  const messagesEndRef = useRef<HTMLDivElement>(null);
  const composerRef = useRef<ChatComposerHandle>(null);
  const atBottomRef = useRef(true);
  const onAttachErrorRef = useRef<(sid: string, message: string) => void>(() => {});
  const onCommittedStateRef = useRef<(owner: string, state: SessionState) => void>(() => {});
  const handleAttachError = useCallback((sid: string, message: string) => {
    onAttachErrorRef.current(sid, message);
  }, []);

  const { activeAttached, ensureAttachment, invalidateAttachment } = usePresenceAttachment({
    activePersonaSid,
    activeSessionMatched,
    sessions,
    sessionOwners,
    irReconnect,
    onAttachError: handleAttachError,
  });

  const persona = useSessionPreference(activePersonaSid, '/api/chat/persona', 'name', activeAttached);
  const primary = useSessionPreference(activePersonaSid, '/api/chat/primary', 'agent', activeAttached);
  const activePersona = persona.value;
  const activeAgent = primary.value;

  const liveSessionIds = useMemo(() => sessions.map(s => s.aimeeSid), [sessions]);

  const {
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
  } = useIRSessionStream({
    activeAimeeSid,
    activeAttached,
    activeContextSid,
    irReconnect,
    liveSessionIds,
    onCommittedState: onCommittedStateRef,
  });

  onAttachErrorRef.current = (sid, message) => {
    setIRTransportErrors(prev => ({ ...prev, [sid]: message }));
  };

  const {
    working,
    retainedSendDrafts,
    setRetainedSendDrafts,
    sendErrors,
    setSendErrors,
    titleFromCommittedUser,
    abortActiveSends,
    sendMessage,
  } = useChatSendQueue({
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
    onLspDiagnostics: setLspDiag,
    primaryPending: primary.pending,
    personaPending: persona.pending,
  });

  onCommittedStateRef.current = titleFromCommittedUser;

  const {
    channels,
    activeChannel,
    setActiveChannel,
    channelsOpen,
    setChannelsOpen,
    channelMsgs,
    selectChannel,
    createChannel,
    sendChannelMessage,
  } = useChannels(abortActiveSends);

  const {
    workflowChannel,
    workflowInfo,
    workflowLoading,
    workflowError,
    workflowChanged,
    refreshWorkflow,
    pauseWorkflow,
    setCurrentWorkflowChannel,
  } = useWorkflowStatus({
    activeSession,
    patchSession,
    enabled: !activeChannel,
  });

  /* Auto-scroll. Instant, not smooth: avoids compositor churn during live streams. */
  const handleMessagesScroll = useCallback((e: React.UIEvent<HTMLDivElement>) => {
    const el = e.currentTarget;
    atBottomRef.current = el.scrollHeight - el.scrollTop - el.clientHeight < 80;
  }, []);
  const scrollToBottom = useCallback(() => {
    if (!atBottomRef.current) return;
    messagesEndRef.current?.scrollIntoView({ behavior: 'auto', block: 'end' });
  }, []);

  const [visibleCount, setVisibleCount] = useState(TRANSCRIPT_WINDOW);
  useEffect(() => { setVisibleCount(TRANSCRIPT_WINDOW); }, [activePersonaSid]);

  const hiddenCount = Math.max(0, (canonicalState?.messages.length ?? 0) - visibleCount);

  const { lastUsage, sessionUsage, userMsgCount } = useMemo(() => {
    const msgs = canonicalState?.messages ?? [];
    let last: { in: number; out: number; cost: number } | null = null;
    let totalIn = 0;
    let totalOut = 0;
    let userCount = 0;
    for (const m of msgs) {
      if (m.role === 'user') {
        userCount++;
      } else if (m.role === 'assistant') {
        if (m.usage) {
          totalIn += m.usage.input;
          totalOut += m.usage.output;
          last = { in: m.usage.input, out: m.usage.output, cost: 0 };
        } else {
          last = null;
        }
      }
    }
    return {
      lastUsage: last,
      sessionUsage: { in: totalIn, out: totalOut, cost: 0, kind: 'realized' },
      userMsgCount: userCount,
    };
  }, [canonicalState]);

  useEffect(() => {
    scrollToBottom();
  }, [canonicalState, irReady, activeAimeeSid, scrollToBottom]);

  /* Bootstrap banner */
  useEffect(() => {
    const controller = new AbortController();
    const qs = projectRoot ? `?cwd=${encodeURIComponent(projectRoot)}` : '';
    fetch(`/api/chat/bootstrap-status${qs}`, { signal: controller.signal })
      .then(r => r.json())
      .then((bs: BootstrapStatus) => {
        if (controller.signal.aborted) return;
        if (!bs.has_rules && !loadRulesBannerDismissed(projectRoot)) {
          setBanner({ stacks: bs.stacks ?? [] });
        } else {
          setBanner(null);
          if (bs.has_rules) saveRulesBannerDismissed(false, projectRoot);
        }
      })
      .catch(() => {});
    return () => controller.abort();
  }, [projectRoot]);

  /* Initial sidebar/toolbar metadata loads */
  useEffect(() => {
    const controller = new AbortController();
    const opts = { signal: controller.signal };
    fetch('/api/chat/prompt-tier', opts)
      .then(r => r.json())
      .then((d: { prompt_tier?: string }) => {
        if (controller.signal.aborted) return;
        const t = d.prompt_tier;
        if (t === 'MINIMAL' || t === 'STANDARD' || t === 'EXTENDED') setPromptTier(t);
      })
      .catch(() => {});
    fetch('/api/chat/skills', opts)
      .then(r => r.json())
      .then((d: { skills?: string[]; active?: string }) => {
        if (controller.signal.aborted) return;
        setAvailableSkills(d.skills ?? []);
        setActiveSkill(d.active ?? '');
      })
      .catch(() => {});
    fetch('/api/chat/personas', opts)
      .then(r => r.json())
      .then((d: { personas?: PersonaInfo[] }) => {
        if (!controller.signal.aborted) setAvailablePersonas(d.personas ?? []);
      })
      .catch(() => {});
    fetch('/api/models', opts)
      .then(r => r.json())
      .then((d: { models?: ModelInfo[]; agents?: ModelInfo[]; default_agent?: string }) => {
        if (controller.signal.aborted) return;
        setAgents(d.models ?? d.agents ?? []);
        setDefaultAgent(d.default_agent ?? '');
      })
      .catch(() => {});
    fetch('/api/metrics', opts)
      .then(r => r.json())
      .then((d: MetricRow[]) => {
        if (!controller.signal.aborted && Array.isArray(d)) setAllTimeMetrics(d);
      })
      .catch(() => {});
    return () => controller.abort();
  }, []);

  const pluginsAbortRef = useRef<AbortController | null>(null);
  const refreshPlugins = useCallback(async () => {
    pluginsAbortRef.current?.abort();
    const controller = new AbortController();
    pluginsAbortRef.current = controller;
    setPluginsLoading(true);
    try {
      const resp = await fetch('/api/plugins', { signal: controller.signal });
      if (controller.signal.aborted) return;
      if (!resp.ok) {
        setPluginLoaderAvailable(false);
        setPlugins([]);
        setPluginsError(null);
        return;
      }
      const data = await resp.json() as PluginInfo[];
      if (controller.signal.aborted) return;
      setPluginLoaderAvailable(true);
      setPlugins(Array.isArray(data) ? data : []);
      setPluginsError(null);
    } catch {
      if (controller.signal.aborted) return;
      setPluginLoaderAvailable(false);
      setPlugins([]);
      setPluginsError('Failed to load plugins');
    } finally {
      if (!controller.signal.aborted) setPluginsLoading(false);
    }
  }, []);

  useEffect(() => {
    void refreshPlugins();
    return () => { pluginsAbortRef.current?.abort(); };
  }, [refreshPlugins]);
  useEffect(() => { if (pluginsOpen) void refreshPlugins(); }, [pluginsOpen, refreshPlugins]);

  const changePromptTier = useCallback(async (tier: 'MINIMAL' | 'STANDARD' | 'EXTENDED') => {
    try {
      const resp = await apiFetch('/api/chat/prompt-tier', { method: 'POST', body: JSON.stringify({ tier }) });
      if (resp.ok) setPromptTier(tier);
    } catch { /* ignore */ }
  }, []);

  const changeSkill = useCallback(async (skill: string) => {
    try {
      const resp = await apiFetch('/api/chat/skill', { method: 'POST', body: JSON.stringify({ skill }) });
      if (resp.ok) setActiveSkill(skill);
    } catch { /* ignore */ }
  }, []);

  const togglePlugin = useCallback(async (name: string) => {
    try {
      const resp = await apiFetch(`/api/plugins/${encodeURIComponent(name)}/toggle`, {
        method: 'POST',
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
  }, []);

  const handleToggleContext = useCallback(() => {
    setContextOpen(o => !o);
    setPluginsOpen(false);
    setRulesOpen(false);
  }, []);

  const handleTogglePlugins = useCallback(() => {
    setPluginsOpen(o => !o);
    setRulesOpen(false);
    setContextOpen(false);
  }, []);

  const handleToggleRules = useCallback(() => {
    setRulesOpen(o => !o);
    setPluginsOpen(false);
    setContextOpen(false);
  }, []);

  const handleRefreshPlugins = useCallback(() => {
    void refreshPlugins();
  }, [refreshPlugins]);

  const handleTogglePlugin = useCallback((name: string) => {
    void togglePlugin(name);
  }, [togglePlugin]);

  const handleDeselectChannel = useCallback(() => {
    setActiveChannel(null);
  }, [setActiveChannel]);

  const handleCreateChannel = useCallback((name: string) => {
    void createChannel(name);
  }, [createChannel]);

  const handleSendChannelMessage = useCallback((text: string) => {
    void sendChannelMessage(text);
  }, [sendChannelMessage]);

  const handleRefreshWorkflow = useCallback(() => {
    void refreshWorkflow();
  }, [refreshWorkflow]);

  const handlePauseWorkflow = useCallback(() => {
    void pauseWorkflow();
  }, [pauseWorkflow]);

  const handleDismissRetainedDraft = useCallback(() => {
    setRetainedSendDrafts(prev => {
      const next = { ...prev };
      delete next[activeAimeeSid];
      return next;
    });
  }, [activeAimeeSid, setRetainedSendDrafts]);

  function clearChat() {
    const nextAimeeSid = newAimeeSessionId();
    if (activeSession) patchSession(activeSession.id, {
      claudeSid: '', aimeeSid: nextAimeeSid, attachId: '',
    });
  }

  async function generateRules() {
    try {
      const r = await apiFetch('/api/chat/init-rules', {
        method: 'POST',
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

  return (
    <div className="chat-shell" style={{
      display: 'flex', flexDirection: 'column', height: '100%',
      overflow: 'hidden', background: tokens.surface,
    }}>
      {/* Reserve the tutorial launcher's top-right corner so "?" does not overlap Clear. */}
      <div className="chat-session-toolbar" style={{ display: 'flex', alignItems: 'center', gap: 8, paddingRight: 48, boxSizing: 'border-box' }}>
        <div style={{ flex: 1, minWidth: 0 }}>
          <SessionProjectPicker />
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

      {/* Main content area: channel sidebar + chat + optional side drawers */}
      <div style={{ display: 'flex', flex: 1, overflow: 'hidden', position: 'relative' }}>
        {channelsOpen && <aside id="chat-channels" className="chat-channels" aria-label="Channels">
          <ChannelSidebar
            channels={channels}
            activeChannel={activeChannel}
            onSelect={selectChannel}
            onDeselect={handleDeselectChannel}
            onCreateChannel={handleCreateChannel}
          />
        </aside>}

        <div className="chat-column" style={{ flex: 1, minWidth: 0, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
        {activeChannel ? (
          <ChannelView
            channelName={activeChannel}
            messages={channelMsgs[activeChannel] ?? EMPTY_CHANNEL_MSGS}
            agents={agents}
            onSend={handleSendChannelMessage}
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
        onRefresh={handleRefreshWorkflow}
        onPause={handlePauseWorkflow}
      /></details>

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
        <IRTranscript state={canonicalState ?? fallbackSession} onReply={replyControl}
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

      <ChatComposer
        ref={composerRef}
        retainedDraft={activeSessionMatched ? retainedSendDrafts[activeAimeeSid] : undefined}
        onDismissRetainedDraft={handleDismissRetainedDraft}
        onSend={sendMessage}
        steering={working || remoteTurnActive}
        busy={working || remoteTurnActive}
        disabled={primary.pending || persona.pending || !activeSessionMatched || !irReady[activeAimeeSid] || failedHistory.current.has(activeAimeeSid)}
      >
      <div role="group" aria-label="Session preferences" style={{
        padding: '4px 16px', background: tokens.surfaceAlt,
        borderTop: `1px solid ${tokens.borderLight}`,
        display: 'flex', flexWrap: 'wrap', alignItems: 'center', gap: '6px 12px', flexShrink: 0,
      }}>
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
            options={PROMPT_TIER_OPTIONS}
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
      </ChatComposer>

        </>)}{/* end chat/channel conditional */}
        </div>{/* end chat column */}

        <ContextPanel
          open={contextOpen}
          onToggle={handleToggleContext}
          sessionUsage={sessionUsage}
          sessionId={activeAimeeSid}
          msgCount={userMsgCount}
          metrics={allTimeMetrics}
        />

        {pluginLoaderAvailable && <PluginsPanel
          open={pluginsOpen}
          plugins={plugins}
          loading={pluginsLoading}
          error={pluginsError}
          onToggle={handleTogglePlugins}
          onRefresh={handleRefreshPlugins}
          onPluginToggle={handleTogglePlugin}
        />}

        <RulesPanel open={rulesOpen} onToggle={handleToggleRules} />
      </div>
    </div>
  );
}
