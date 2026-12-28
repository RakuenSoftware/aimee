import { useCallback, useEffect, useRef, useState } from 'react';
import { healthBanner, type HealthBanner as Banner, type HealthSnapshot } from '../setup/health';
import { getCsrf as csrf } from '../api/client';
import { useVisibilityInterval } from '../hooks/useVisibilityInterval';

/* Full-width strip below the header, shown only when a dependency is actually
 * down. It exists because a degraded instance is otherwise indistinguishable
 * from a healthy one: search just returns nothing, and the user concludes their
 * content isn't there rather than that aimee can't reach its own services.
 *
 * Not dismissible. A dismissed banner would leave the user back in the state
 * this is here to prevent, and it disappears on its own the moment the
 * dependency recovers. All wording/threshold logic lives in the tested
 * setup/health module; this component only polls and renders. */

const POLL_MS = 30_000;

export default function HealthBanner() {
  const [banner, setBanner] = useState<Banner | null>(null);
  const mountedRef = useRef(true);
  const abortRef = useRef<AbortController | null>(null);

  useEffect(() => {
    mountedRef.current = true;
    return () => {
      mountedRef.current = false;
      abortRef.current?.abort();
    };
  }, []);

  const poll = useCallback(async () => {
    abortRef.current?.abort();
    const controller = new AbortController();
    abortRef.current = controller;
    let snap: HealthSnapshot | null = null;
    try {
      const r = await fetch('/api/ready', {
        headers: { 'X-CSRF-Token': csrf() },
        signal: controller.signal,
      });
      snap = (await r.json()) as HealthSnapshot;
    } catch {
      /* A failed poll is not itself evidence of a degraded server (the browser
         may be offline, or mid-reload). Leave the last known state alone
         rather than flapping the banner on every transient fetch error. */
      return;
    }
    if (mountedRef.current && !controller.signal.aborted) setBanner(healthBanner(snap));
  }, []);

  useVisibilityInterval(() => {
    void poll();
  }, POLL_MS, { immediate: true });

  if (!banner) return null;

  return (
    <div
      role="status"
      aria-live="polite"
      style={{
        flexShrink: 0, background: 'var(--sg-warning-bg)', borderBottom: '1px solid var(--sg-warning-dark)',
        color: 'var(--sg-warning)', padding: '8px 14px', fontSize: 13, lineHeight: 1.45,
      }}
    >
      <strong style={{ color: 'var(--sg-warning-border)' }}>{banner.title}</strong>
      <div style={{ color: 'var(--sg-warning)', marginTop: 2 }}>{banner.detail}</div>
    </div>
  );
}
