// Minimal fetch helpers for the kb-console SPA. Every call is same-origin with
// credentials (the HttpOnly session cookie); mutating calls carry the per-session
// CSRF token the backend issued at login.

let csrfToken = '';
let unauthorizedHandler: (() => void) | null = null;

export function setCsrf(token: string) {
  csrfToken = token;
}

export function setUnauthorizedHandler(handler: (() => void) | null) {
  unauthorizedHandler = handler;
}

function handleUnauthorized(status: number) {
  if (status === 401) {
    csrfToken = '';
    unauthorizedHandler?.();
  }
}

// ApiError carries the HTTP status so callers can branch (e.g. 409) without
// brittle string-matching on the message.
export class ApiError extends Error {
  status: number;
  fleetAck: string;
  constructor(status: number, fleetAck = '') {
    super(`HTTP ${status}`);
    this.name = 'ApiError';
    this.status = status;
    this.fleetAck = fleetAck;
  }
}

export async function apiGet<T = unknown>(path: string, opts?: { signal?: AbortSignal }): Promise<T> {
  const init: RequestInit = { credentials: 'same-origin' };
  if (opts?.signal) init.signal = opts.signal;
  const r = await fetch(`/api${path}`, init);
  if (!r.ok) {
    handleUnauthorized(r.status);
    throw new ApiError(r.status);
  }
  return r.json() as Promise<T>;
}

export async function apiGetText(path: string, opts?: { signal?: AbortSignal }): Promise<string> {
  const init: RequestInit = { credentials: 'same-origin' };
  if (opts?.signal) init.signal = opts.signal;
  const r = await fetch(`/api${path}`, init);
  if (!r.ok) {
    handleUnauthorized(r.status);
    throw new ApiError(r.status);
  }
  return r.text();
}

export async function apiSend<T = unknown>(
  method: string,
  path: string,
  body?: unknown,
  opts?: { signal?: AbortSignal },
): Promise<T> {
  const init: RequestInit = {
    method,
    credentials: 'same-origin',
    headers: { 'Content-Type': 'application/json', 'X-CSRF-Token': csrfToken },
    body: body === undefined ? undefined : JSON.stringify(body),
  };
  if (opts?.signal) init.signal = opts.signal;
  const r = await fetch(`/api${path}`, init);
  if (!r.ok) {
    handleUnauthorized(r.status);
    throw new ApiError(r.status);
  }
  return r.json() as Promise<T>;
}

export async function fleetSend(method: string, path: string, body?: unknown): Promise<string> {
  const r = await fetch(`/api${path}`, {
    method,
    credentials: 'same-origin',
    headers: { 'Content-Type': 'application/json', 'X-CSRF-Token': csrfToken },
    body: body === undefined ? undefined : JSON.stringify(body),
  });
  const ack = r.headers.get('X-Aimee-Fleet-Ack') ?? '';
  if (!r.ok) throw new ApiError(r.status, ack);
  return ack;
}

export async function acknowledgeFleetMutation(ack: string): Promise<void> {
  const r = await fetch('/api/fleet/ack', {
    method: 'POST',
    credentials: 'same-origin',
    headers: { 'X-CSRF-Token': csrfToken, 'X-Aimee-Fleet-Ack': ack },
  });
  if (!r.ok) throw new ApiError(r.status);
}

export interface SessionInfo {
  csrf: string;
  break_glass: boolean;
  fleet_indeterminate: boolean;
}

// loadSession returns the current session (and stashes its CSRF token) or null.
export async function loadSession(): Promise<SessionInfo | null> {
  const r = await fetch('/api/session', { credentials: 'same-origin' });
  if (!r.ok) return null;
  const s = (await r.json()) as SessionInfo;
  setCsrf(s.csrf);
  return s;
}

// login exchanges an OIDC id_token (or a break-glass bearer) for a session.
export async function login(payload: { id_token?: string; break_glass_bearer?: string }): Promise<SessionInfo> {
  const r = await fetch('/api/login', {
    method: 'POST',
    credentials: 'same-origin',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(payload),
  });
  if (!r.ok) throw new Error(`login failed: ${r.status}`);
  const s = (await r.json()) as SessionInfo;
  setCsrf(s.csrf);
  return s;
}

// logout revokes the console session server-side and clears local CSRF state.
export async function logout(): Promise<void> {
  try {
    await fetch('/api/logout', {
      method: 'POST',
      credentials: 'same-origin',
      headers: { 'X-CSRF-Token': csrfToken },
    });
  } finally {
    csrfToken = '';
  }
}

// Preserve native JSON number tokens and the complete native response verbatim.
export async function apiSendRaw(method: string, path: string, body: string): Promise<{ status: number; ok: boolean; text: string }> {
  const response = await fetch(`/api${path}`, {
    method,
    credentials: 'same-origin',
    headers: { 'Content-Type': 'application/json', 'X-CSRF-Token': csrfToken },
    body,
  });
  return { status: response.status, ok: response.ok, text: await response.text() };
}
