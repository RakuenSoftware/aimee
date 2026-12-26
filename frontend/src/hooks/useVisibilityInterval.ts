import { useEffect, useRef } from 'react';

export interface VisibilityIntervalOptions {
  /** Run the callback immediately on mount/change. Default: false. */
  immediate?: boolean;
  /** Also invoke callback when the window regains focus or becomes visible. Default: false. */
  refreshOnFocus?: boolean;
}

/** Visibility-aware polling interval: skips ticks while the tab is hidden to
 * avoid unnecessary background network requests and re-renders. */
export function useVisibilityInterval(
  callback: () => void,
  delayMs: number | null,
  options?: VisibilityIntervalOptions,
): void {
  const saved = useRef(callback);
  saved.current = callback;
  const immediate = options?.immediate ?? false;
  const refreshOnFocus = options?.refreshOnFocus ?? false;

  useEffect(() => {
    if (delayMs === null) return;
    const tick = () => {
      if (typeof document !== 'undefined' && document.visibilityState === 'hidden') return;
      saved.current();
    };
    if (immediate) saved.current();
    const id = window.setInterval(tick, delayMs);
    const onVisible = () => {
      if (typeof document === 'undefined' || document.visibilityState !== 'hidden') {
        saved.current();
      }
    };
    if (refreshOnFocus) {
      window.addEventListener('focus', onVisible);
      document.addEventListener('visibilitychange', onVisible);
    }
    return () => {
      window.clearInterval(id);
      if (refreshOnFocus) {
        window.removeEventListener('focus', onVisible);
        document.removeEventListener('visibilitychange', onVisible);
      }
    };
  }, [delayMs, immediate, refreshOnFocus]);
}
