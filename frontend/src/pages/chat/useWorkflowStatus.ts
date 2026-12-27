import { useCallback, useEffect, useRef, useState } from 'react';
import { apiFetch } from '../../api/client';
import { useVisibilityInterval } from '../../hooks/useVisibilityInterval';
import type { Session } from '../../SessionContext';
import type { WorkflowSessionInfo } from './chatTypes';

export interface UseWorkflowStatusOptions {
  activeSession: Session | null;
  patchSession: (id: string, patch: Partial<Omit<Session, 'messages'>>) => void;
  enabled: boolean;
}

export function useWorkflowStatus({ activeSession, patchSession, enabled }: UseWorkflowStatusOptions) {
  const [workflowInfo, setWorkflowInfo] = useState<WorkflowSessionInfo | null>(null);
  const [workflowLoading, setWorkflowLoading] = useState(false);
  const [workflowError, setWorkflowError] = useState<string | null>(null);
  const [workflowChanged, setWorkflowChanged] = useState(false);
  const workflowUpdatedAtRef = useRef<string | null>(null);
  const abortRef = useRef<AbortController | null>(null);
  const reqIdRef = useRef(0);

  const workflowChannel = ((activeSession?.workflowChannel ?? '').trim()
    || (activeSession?.name ?? '').trim()
    || 'general');

  const refreshWorkflow = useCallback(async (background = false) => {
    abortRef.current?.abort();
    const channel = workflowChannel.trim();
    if (!channel) {
      setWorkflowInfo(prev => (prev === null ? prev : null));
      setWorkflowError(prev => (prev === null ? prev : null));
      setWorkflowLoading(false);
      workflowUpdatedAtRef.current = null;
      return;
    }

    const controller = new AbortController();
    abortRef.current = controller;
    const reqId = ++reqIdRef.current;
    if (!background) setWorkflowLoading(true);
    try {
      const resp = await fetch(`/api/sessions/workflows/channel/${encodeURIComponent(channel)}`, {
        signal: controller.signal,
      });
      if (reqId !== reqIdRef.current) return;
      if (resp.status === 404 || resp.status === 502 || resp.status === 503 || resp.status === 504) {
        setWorkflowInfo(prev => (prev === null ? prev : null));
        setWorkflowError(prev => (prev === null ? prev : null));
        workflowUpdatedAtRef.current = null;
        return;
      }
      if (!resp.ok) {
        const text = await resp.text();
        if (reqId !== reqIdRef.current) return;
        let msg = `Workflow state unavailable (${resp.status})`;
        try {
          const parsed = JSON.parse(text) as { error?: string };
          if (parsed.error) msg = parsed.error;
        } catch { /* ignore */ }
        setWorkflowInfo(prev => (prev === null ? prev : null));
        setWorkflowError(prev => (prev === msg ? prev : msg));
        return;
      }
      const data = await resp.json() as WorkflowSessionInfo & { error?: string };
      if (reqId !== reqIdRef.current) return;
      if (data.error) {
        const err = data.error;
        if (err.includes('not found')) {
          setWorkflowInfo(prev => (prev === null ? prev : null));
          setWorkflowError(prev => (prev === null ? prev : null));
          workflowUpdatedAtRef.current = null;
        } else {
          setWorkflowInfo(prev => (prev === null ? prev : null));
          setWorkflowError(prev => (prev === err ? prev : err));
        }
        return;
      }

      if (workflowUpdatedAtRef.current && workflowUpdatedAtRef.current !== data.updated_at) {
        setWorkflowChanged(true);
      }
      const unchanged = workflowUpdatedAtRef.current === data.updated_at;
      workflowUpdatedAtRef.current = data.updated_at;
      setWorkflowInfo(prev => (unchanged && prev && prev.id === data.id && prev.status === data.status ? prev : data));
      setWorkflowError(prev => (prev === null ? prev : null));
    } catch {
      if (controller.signal.aborted || reqId !== reqIdRef.current) return;
      setWorkflowInfo(prev => (prev === null ? prev : null));
      setWorkflowError(prev => (prev === null ? prev : null));
      workflowUpdatedAtRef.current = null;
    } finally {
      if (!background && reqId === reqIdRef.current) setWorkflowLoading(false);
    }
  }, [workflowChannel]);

  useEffect(() => {
    if (!enabled) return;
    const timer = window.setTimeout(() => { void refreshWorkflow(false); }, 150);
    return () => {
      window.clearTimeout(timer);
      abortRef.current?.abort();
    };
  }, [enabled, refreshWorkflow]);

  useEffect(() => {
    if (!workflowChanged) return;
    const timer = window.setTimeout(() => setWorkflowChanged(false), 4000);
    return () => window.clearTimeout(timer);
  }, [workflowChanged]);

  useVisibilityInterval(() => {
    void refreshWorkflow(true);
  }, enabled ? 10000 : null);

  const setCurrentWorkflowChannel = useCallback((value: string) => {
    if (activeSession) patchSession(activeSession.id, { workflowChannel: value });
  }, [activeSession, patchSession]);

  const pauseWorkflow = useCallback(async () => {
    if (!workflowInfo) return;
    try {
      await apiFetch(`/api/sessions/workflows/${workflowInfo.id}/pause`, {
        method: 'POST',
        body: JSON.stringify({ reason: `Paused from webchat channel ${workflowChannel}` }),
      });
      await refreshWorkflow();
    } catch { /* ignore */ }
  }, [workflowInfo, workflowChannel, refreshWorkflow]);

  return {
    workflowChannel,
    workflowInfo,
    workflowLoading,
    workflowError,
    workflowChanged,
    refreshWorkflow,
    pauseWorkflow,
    setCurrentWorkflowChannel,
  };
}
