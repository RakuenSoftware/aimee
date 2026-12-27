import { useCallback, useEffect, useRef, useState } from 'react';
import type { MutableRefObject } from 'react';
import { apiFetch } from '../../api/client';
import type { Session } from '../../SessionContext';

export interface UsePresenceAttachmentOptions {
  activePersonaSid: string;
  activeSessionMatched: boolean;
  sessions: Session[];
  sessionOwners: MutableRefObject<Session[]>;
  irReconnect: number;
  onAttachError: (sid: string, message: string) => void;
}

export function usePresenceAttachment({
  activePersonaSid,
  activeSessionMatched,
  sessions,
  sessionOwners,
  irReconnect,
  onAttachError,
}: UsePresenceAttachmentOptions) {
  const attached = useRef(new Map<string, string>());
  const attaching = useRef(new Map<string, Promise<string>>());
  const attachmentMounted = useRef(false);
  const [attachmentReady, setAttachmentReady] = useState<Record<string, boolean>>({});
  const onAttachErrorRef = useRef(onAttachError);
  onAttachErrorRef.current = onAttachError;

  const detachAttachment = useCallback((sid: string, attachId: string) => {
    void apiFetch('/api/chat/detach', {
      method: 'POST',
      keepalive: true,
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
    const request = apiFetch('/api/chat/attach', {
      method: 'POST',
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
  }, [detachAttachment, sessionOwners]);

  const invalidateAttachment = useCallback((sid: string) => {
    const old = attached.current.get(sid);
    attached.current.delete(sid);
    if (old) detachAttachment(sid, old);
    setAttachmentReady(prev => ({ ...prev, [sid]: false }));
  }, [detachAttachment]);

  useEffect(() => {
    let disposed = false;
    if (activeSessionMatched && activePersonaSid) {
      void ensureAttachment(activePersonaSid).catch(error => {
        if (!disposed) {
          onAttachErrorRef.current(
            activePersonaSid,
            error instanceof Error ? error.message : 'Could not attach conversation',
          );
        }
      });
    }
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

  return {
    activeAttached: !!attachmentReady[activePersonaSid],
    ensureAttachment,
    invalidateAttachment,
  };
}
