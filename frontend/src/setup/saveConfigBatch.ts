import { saveConfigValue, type ConfigMap } from './configApi';
import { isRestartKey } from './wizardSteps';

export interface SaveConfigBatchEntry {
  key: string;
  /** The string-comparable value used to skip unchanged keys against `current[key]`. */
  comparable: string;
  /** The typed value sent to `/api/config/set` (defaults to `comparable`). */
  value?: unknown;
  /** Skip this entry unconditionally (e.g. preserving a vaulted presence boolean). */
  skip?: boolean;
}

export interface SaveConfigBatchOptions {
  fetchImpl?: typeof fetch;
  /** Existing pending restart keys to merge into the returned restart list. */
  initialRestart?: Iterable<string>;
  /** Store echoed values as strings (mirrors KnowledgeBase's string-typed map). */
  stringifySavedValue?: boolean;
}

export interface SaveConfigBatchResult {
  ok: boolean;
  /** Updated config snapshot containing every key that succeeded before any failure. */
  savedCfg: ConfigMap;
  /** Restart-class keys modified by this batch (plus any `initialRestart`). */
  restartKeys: string[];
  /** Key that failed, when `ok === false`. */
  failedKey?: string;
  /** Error message for the failing key, when `ok === false`. */
  error?: string;
}

/** Persist a batch of config entries via `saveConfigValue`, skipping unchanged
 * keys and aborting on the first failure while retaining every key that already
 * succeeded. Lives in a sibling module to `./configApi` so Vitest mocks of
 * `configApi` intercept every write automatically. */
export async function saveConfigBatch(
  current: ConfigMap,
  entries: SaveConfigBatchEntry[],
  opts?: SaveConfigBatchOptions,
): Promise<SaveConfigBatchResult> {
  const savedCfg: ConfigMap = { ...current };
  const restart = new Set<string>(opts?.initialRestart);
  for (const entry of entries) {
    if (entry.skip) continue;
    const original = current[entry.key] == null ? '' : String(current[entry.key]);
    if (entry.comparable === original) continue;
    const payload = entry.value !== undefined ? entry.value : entry.comparable;
    const res = await saveConfigValue(entry.key, payload, opts?.fetchImpl ? { fetchImpl: opts.fetchImpl } : undefined);
    if (!res.ok) {
      return {
        ok: false,
        savedCfg,
        restartKeys: Array.from(restart),
        failedKey: entry.key,
        error: res.error ?? 'unknown error',
      };
    }
    const stored = res.value !== undefined ? res.value : payload;
    savedCfg[entry.key] = opts?.stringifySavedValue ? String(stored) : stored;
    if (isRestartKey(entry.key)) restart.add(entry.key);
  }
  return { ok: true, savedCfg, restartKeys: Array.from(restart) };
}
