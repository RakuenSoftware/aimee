import { useCallback, useEffect, useRef, useState } from 'react';
import { apiFetch, withBasePath } from '../../api/client';
import type { Message } from '../../ir/session';
import { mergeChannelMessages, type ChannelMessage } from './channelMessages';
import { loadActiveChannel, saveActiveChannel, type ChannelInfo } from './chatTypes';

export function useChannels(onSelectReset: () => void) {
  const [channels, setChannels] = useState<ChannelInfo[]>([]);
  const [activeChannel, setActiveChannel] = useState<string | null>(loadActiveChannel);
  const [channelsOpen, setChannelsOpen] = useState(() => !!loadActiveChannel());
  const [channelMsgs, setChannelMsgs] = useState<Record<string, ChannelMessage[]>>({});
  const channelSseRef = useRef<EventSource | null>(null);

  useEffect(() => {
    const controller = new AbortController();
    fetch('/api/channels', { signal: controller.signal })
      .then(r => r.json())
      .then((d: { channels?: ChannelInfo[] }) => {
        if (!controller.signal.aborted) setChannels(d.channels ?? []);
      })
      .catch(() => {});
    return () => controller.abort();
  }, []);

  useEffect(() => { saveActiveChannel(activeChannel); }, [activeChannel]);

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
        }).catch(() => {});
    };
    const es = new EventSource(withBasePath(`/api/channels/${encodeURIComponent(activeChannel)}/events`));
    channelSseRef.current = es;
    // Refresh immediately for the initial snapshot, and again on SSE reconnects
    // without firing a duplicate fetch on the first open event. Merge snapshots
    // with live arrivals instead of replacing the live timeline.
    let openedOnce = false;
    es.addEventListener('open', () => {
      if (openedOnce) refresh();
      openedOnce = true;
    });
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
  }, [activeChannel]);

  const selectChannel = useCallback((name: string) => {
    onSelectReset();
    setActiveChannel(name);
    setChannelsOpen(false);
    setChannelMsgs(prev => prev[name] ? prev : { ...prev, [name]: [] });
  }, [onSelectReset]);

  const createChannel = useCallback(async (name: string) => {
    try {
      const resp = await apiFetch('/api/channels', {
        method: 'POST',
        body: JSON.stringify({ name }),
      });
      if (!resp.ok) return;
      const listResp = await fetch('/api/channels');
      if (!listResp.ok) return;
      const d = await listResp.json() as { channels?: ChannelInfo[] };
      setChannels(d.channels ?? []);
      selectChannel(name);
    } catch { /* ignore */ }
  }, [selectChannel]);

  const sendChannelMessage = useCallback(async (text: string) => {
    if (!activeChannel) return;
    try {
      await apiFetch(`/api/channels/${encodeURIComponent(activeChannel)}/messages`, {
        method: 'POST',
        body: JSON.stringify({ message: { role: 'user', blocks: [{ type: 'text', text }] } satisfies Message }),
      });
    } catch { /* ignore */ }
  }, [activeChannel]);

  return {
    channels,
    activeChannel,
    setActiveChannel,
    channelsOpen,
    setChannelsOpen,
    channelMsgs,
    selectChannel,
    createChannel,
    sendChannelMessage,
  };
}
