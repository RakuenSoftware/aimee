import { useCallback, useEffect, useRef, useState } from 'react';
import { apiPostJsonOrThrow } from '../api/client';

export type OAuthVendor = 'claude' | 'codex' | 'gemini' | 'vibe';

export interface OAuthStartResponse {
  url: string;
  code?: string;
  session: string;
  needs_code_back?: boolean;
}

export interface OAuthPollResponse {
  state?: string;
  agent?: string;
  error?: string;
}

export interface OAuthSessionState {
  session: string;
  url: string;
  code: string;
  needsCodeBack: boolean;
}

async function postOAuth<T>(url: string, body: unknown, signal?: AbortSignal): Promise<T> {
  const data = await apiPostJsonOrThrow<T & { status?: string; message?: string; error?: string }>(
    url,
    body,
    signal ? { signal } : undefined,
  );
  if (data && typeof data === 'object' && data.status && data.status !== 'ok') {
    throw new Error(data.error || data.message || `request failed (${data.status})`);
  }
  return data;
}

export interface UseOAuthFlowOptions {
  /** Called once polling reports `authenticated`. */
  onAuthenticated: (agent: string, vendor: OAuthVendor) => void | Promise<void>;
  /** Error text when the user clicks Submit with an empty code-back input. */
  emptyCodeError?: string;
  /** Fallback error when polling reports failed without a message. */
  failedError?: string;
  /** Fallback error when polling throws a non-Error value. */
  pollFallbackError?: string;
  /** Fallback error when submitting the code throws a non-Error value. */
  submitFallbackError?: string;
}

export interface OAuthFlowState {
  oauth: OAuthSessionState | null;
  codeBack: string;
  setCodeBack: (value: string) => void;
  busy: boolean;
  polling: boolean;
  signedIn: boolean;
  error: string;
  setError: (value: string) => void;
  start: (vendor: OAuthVendor) => Promise<void>;
  submitCode: (vendor: OAuthVendor) => Promise<void>;
  reset: () => void;
}

/** Shared server-hosted OAuth start / code-back / poll state machine used by
 * both the Providers OAuth modal (`OAuthFlow`) and the Setup wizard / Models
 * chooser (`PrimaryChooser`). */
export function useOAuthFlow({
  onAuthenticated,
  emptyCodeError = 'Paste the authorization code shown after signing in.',
  failedError = 'Sign-in failed or timed out.',
  pollFallbackError = 'Could not check sign-in status.',
  submitFallbackError = 'Could not submit authorization code.',
}: UseOAuthFlowOptions): OAuthFlowState {
  const [oauth, setOauth] = useState<OAuthSessionState | null>(null);
  const [codeBack, setCodeBack] = useState('');
  const [busy, setBusy] = useState(false);
  const [polling, setPolling] = useState(false);
  const [signedIn, setSignedIn] = useState(false);
  const [error, setError] = useState('');

  const alive = useRef(true);
  const pollGen = useRef(0);
  const pollAbortRef = useRef<AbortController | null>(null);
  const pollTimerRef = useRef<ReturnType<typeof setTimeout> | null>(null);
  const onAuthenticatedRef = useRef(onAuthenticated);
  onAuthenticatedRef.current = onAuthenticated;

  const cancelPoll = useCallback(() => {
    pollGen.current++;
    pollAbortRef.current?.abort();
    pollAbortRef.current = null;
    if (pollTimerRef.current !== null) {
      clearTimeout(pollTimerRef.current);
      pollTimerRef.current = null;
    }
  }, []);

  useEffect(() => {
    alive.current = true;
    return () => {
      alive.current = false;
      cancelPoll();
    };
  }, [cancelPoll]);

  const reset = useCallback(() => {
    cancelPoll();
    setOauth(null);
    setCodeBack('');
    setBusy(false);
    setPolling(false);
    setSignedIn(false);
    setError('');
  }, [cancelPoll]);

  const pollOnce = useCallback(
    async (
      vendor: OAuthVendor,
      session: string,
      gen: number,
      signal: AbortSignal,
    ): Promise<'pending' | 'authenticated' | 'failed'> => {
      try {
        const r = await postOAuth<OAuthPollResponse>('/api/models/oauth/poll', { vendor, session }, signal);
        if (!alive.current || pollGen.current !== gen || signal.aborted) return 'pending';
        if (r.state === 'authenticated') {
          setSignedIn(true);
          await onAuthenticatedRef.current(r.agent || vendor, vendor);
          return 'authenticated';
        }
        if (r.state === 'failed') {
          setError(r.error || failedError);
          return 'failed';
        }
        return 'pending';
      } catch (err) {
        if (!alive.current || pollGen.current !== gen || signal.aborted) return 'pending';
        setError(err instanceof Error ? err.message : pollFallbackError);
        return 'failed';
      }
    },
    [failedError, pollFallbackError],
  );

  const runPoll = useCallback(
    async (vendor: OAuthVendor, session: string) => {
      cancelPoll();
      const gen = pollGen.current;
      const controller = new AbortController();
      pollAbortRef.current = controller;
      setPolling(true);
      for (let i = 0; i < 120 && alive.current && pollGen.current === gen && !controller.signal.aborted; i++) {
        const state = await pollOnce(vendor, session, gen, controller.signal);
        if (!alive.current || pollGen.current !== gen || controller.signal.aborted) return;
        if (state === 'authenticated' || state === 'failed') {
          setPolling(false);
          return;
        }
        await new Promise<void>((res) => {
          const onAbort = () => {
            if (pollTimerRef.current !== null) {
              clearTimeout(pollTimerRef.current);
              pollTimerRef.current = null;
            }
            res();
          };
          controller.signal.addEventListener('abort', onAbort, { once: true });
          pollTimerRef.current = setTimeout(() => {
            pollTimerRef.current = null;
            controller.signal.removeEventListener('abort', onAbort);
            res();
          }, 3000);
        });
      }
      if (alive.current && pollGen.current === gen && !controller.signal.aborted) {
        setPolling(false);
        setError('Timed out waiting for sign-in.');
      }
    },
    [cancelPoll, pollOnce],
  );

  const start = useCallback(
    async (vendor: OAuthVendor) => {
      setBusy(true);
      setError('');
      setSignedIn(false);
      try {
        const r = await postOAuth<OAuthStartResponse>('/api/models/oauth/start', { vendor });
        if (!alive.current) return;
        const st: OAuthSessionState = {
          session: r.session,
          url: r.url,
          code: r.code || '',
          needsCodeBack: !!r.needs_code_back,
        };
        setOauth(st);
        setBusy(false);
        if (!st.needsCodeBack) {
          void runPoll(vendor, st.session);
        }
      } catch (err) {
        if (alive.current) {
          setError(err instanceof Error ? err.message : 'Could not start sign-in.');
          setBusy(false);
        }
      }
    },
    [runPoll],
  );

  const submitCode = useCallback(
    async (vendor: OAuthVendor) => {
      if (!oauth) return;
      if (!codeBack.trim()) {
        setError(emptyCodeError);
        return;
      }
      setBusy(true);
      setError('');
      try {
        await postOAuth('/api/models/oauth/code', {
          vendor,
          session: oauth.session,
          code: codeBack.trim(),
        });
        if (!alive.current) return;
        setBusy(false);
        void runPoll(vendor, oauth.session);
      } catch (err) {
        if (alive.current) {
          setError(err instanceof Error ? err.message : submitFallbackError);
          setBusy(false);
        }
      }
    },
    [oauth, codeBack, emptyCodeError, submitFallbackError, runPoll],
  );

  return {
    oauth,
    codeBack,
    setCodeBack,
    busy,
    polling,
    signedIn,
    error,
    setError,
    start,
    submitCode,
    reset,
  };
}
