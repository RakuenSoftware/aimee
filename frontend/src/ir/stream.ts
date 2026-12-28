import { withBasePath } from '../api/client';
import { parseJSON } from './json';

export interface OpenIRSessionStreamOptions {
  sessionId: string;
  cursor: string;
  getCurrentSequence: () => string;
  onEvent: (raw: Record<string, unknown>) => void;
  onReplayComplete: () => void;
  onError: (reason: 'transport' | 'protocol', error?: unknown) => void;
}

/**
 * Open an EventSource for a canonical IR session log (`/api/chat/session-events`),
 * validating the `replay_complete` boundary against the caller's committed sequence
 * and ensuring all listeners stop cleanly once disposed or closed on error.
 */
export function openIRSessionStream({
  sessionId,
  cursor,
  getCurrentSequence,
  onEvent,
  onReplayComplete,
  onError,
}: OpenIRSessionStreamOptions): { source: EventSource; close: () => void } {
  let disposed = false;
  const source = new EventSource(
    withBasePath(`/api/chat/session-events?format=ir&sid=${encodeURIComponent(sessionId)}&cursor=${cursor}`),
  );
  const fail = (reason: 'transport' | 'protocol', error?: unknown) => {
    if (disposed) return;
    disposed = true;
    source.close();
    onError(reason, error);
  };
  source.addEventListener('ir', (message) => {
    if (disposed) return;
    try {
      onEvent(parseJSON((message as MessageEvent<string>).data) as Record<string, unknown>);
    } catch (error) {
      fail('protocol', error);
    }
  });
  source.addEventListener('replay_complete', (message) => {
    if (disposed) return;
    try {
      const boundary = parseJSON((message as MessageEvent<string>).data) as {
        session_id?: string;
        cursor?: string;
      };
      if (
        boundary.session_id !== sessionId ||
        typeof boundary.cursor !== 'string' ||
        !/^(0|[1-9][0-9]*)$/.test(boundary.cursor) ||
        BigInt(boundary.cursor) > BigInt(getCurrentSequence())
      ) {
        throw new Error('Invalid conversation replay boundary');
      }
      onReplayComplete();
    } catch (error) {
      fail('protocol', error);
    }
  });
  const onTransportError = () => {
    fail('transport');
  };
  source.addEventListener('error', onTransportError);
  source.onerror = onTransportError;
  return {
    source,
    close: () => {
      disposed = true;
      source.close();
    },
  };
}
