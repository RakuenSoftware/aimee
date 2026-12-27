import { useCallback, useEffect, useRef, useState } from 'react';

export interface PendingKeysTracker<K extends string | number = string> {
  isPending: (key: K) => boolean;
  anyPending: boolean;
  pendingKeys: ReadonlySet<K>;
  add: (key: K) => void;
  remove: (key: K) => void;
  /** Runs `fn` while marking `key` pending. Concurrent calls for the same key
   * are ignored (returning `undefined`); distinct keys run independently. */
  run: <T>(key: K, fn: () => Promise<T>) => Promise<T | undefined>;
}

/** Tracks in-flight async operations per key so concurrent actions on different
 * rows or fields never clobber each other's pending state, while double-clicks
 * on the same key are blocked immediately via a ref. */
export function usePendingKeys<K extends string | number = string>(): PendingKeysTracker<K> {
  const [pendingKeys, setPendingKeys] = useState<ReadonlySet<K>>(() => new Set());
  const keysRef = useRef<Set<K>>(new Set());
  const mountedRef = useRef(true);

  useEffect(() => {
    mountedRef.current = true;
    return () => {
      mountedRef.current = false;
    };
  }, []);

  const add = useCallback((key: K) => {
    if (keysRef.current.has(key)) return;
    keysRef.current.add(key);
    if (mountedRef.current) setPendingKeys(new Set(keysRef.current));
  }, []);

  const remove = useCallback((key: K) => {
    if (!keysRef.current.has(key)) return;
    keysRef.current.delete(key);
    if (mountedRef.current) setPendingKeys(new Set(keysRef.current));
  }, []);

  const isPending = useCallback((key: K) => pendingKeys.has(key), [pendingKeys]);

  const run = useCallback(async <T,>(key: K, fn: () => Promise<T>): Promise<T | undefined> => {
    if (keysRef.current.has(key)) return undefined;
    add(key);
    try {
      return await fn();
    } finally {
      remove(key);
    }
  }, [add, remove]);

  return {
    isPending,
    anyPending: pendingKeys.size > 0,
    pendingKeys,
    add,
    remove,
    run,
  };
}
