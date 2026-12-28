/** Shared runtime-web API helpers: safe CSRF token lookup and JSON/CSRF fetch. */

export function detectBasePath(): string {
  try {
    if (typeof document !== 'undefined') {
      const meta = document.querySelector('meta[name="aimee-base-path"]')?.getAttribute('content')?.trim() || '';
      if (meta && meta !== '/') {
        return meta.replace(/\/+$/, '');
      }
    }
    if (typeof window !== 'undefined') {
      const pathname = window.location?.pathname || '';
      if (pathname === '/aimee-app' || pathname.startsWith('/aimee-app/')) {
        return '/aimee-app';
      }
    }
  } catch {
    /* ignore */
  }
  return '';
}

export function withBasePath(path: string, basePath = detectBasePath()): string {
  if (!basePath || !path.startsWith('/')) return path;
  if (path === basePath || path.startsWith(`${basePath}/`)) return path;
  return `${basePath}${path}`;
}

export interface ApiRequestOptions {
  signal?: AbortSignal;
}

export function isAbortError(err: unknown): boolean {
  return (
    (err instanceof DOMException && err.name === 'AbortError') ||
    (err instanceof Error && err.name === 'AbortError')
  );
}

export function getCsrf(): string {
  try {
    if (typeof window !== 'undefined') {
      return (window as { _csrf?: string })._csrf || '';
    }
  } catch {
    /* ignore */
  }
  return '';
}

export async function apiFetch(path: string, init?: RequestInit): Promise<Response> {
  return fetch(path, {
    ...init,
    headers: {
      'Content-Type': 'application/json',
      'X-CSRF-Token': getCsrf(),
      ...(init?.headers || {}),
    },
  });
}

export async function apiGetJson<T>(url: string, opts?: ApiRequestOptions): Promise<T> {
  const init: RequestInit = { headers: { 'X-CSRF-Token': getCsrf() } };
  if (opts?.signal) init.signal = opts.signal;
  const r = await fetch(url, init);
  return (await r.json()) as T;
}

export async function apiGetJsonOrThrow<T>(
  url: string,
  fallbackError?: string,
  opts?: ApiRequestOptions,
): Promise<T> {
  const init: RequestInit = { headers: { 'X-CSRF-Token': getCsrf() } };
  if (opts?.signal) init.signal = opts.signal;
  const r = await fetch(url, init);
  let data: unknown = {};
  try {
    data = await r.json();
  } catch {
    /* status carries the failure when body is empty or non-JSON */
  }
  if (!r.ok) {
    const record = data && typeof data === 'object' ? (data as { error?: unknown; message?: unknown }) : {};
    const message = String(record.error || record.message || fallbackError || `HTTP ${r.status}`);
    throw new Error(message);
  }
  return data as T;
}

export async function apiSendJson<T>(
  method: 'POST' | 'PUT' | 'DELETE',
  url: string,
  body?: unknown,
  opts?: ApiRequestOptions,
): Promise<{ status: number; data: T }> {
  const headers: Record<string, string> = { 'X-CSRF-Token': getCsrf() };
  if (body !== undefined) headers['Content-Type'] = 'application/json';
  const init: RequestInit = {
    method,
    headers,
    body: body === undefined ? undefined : JSON.stringify(body),
  };
  if (opts?.signal) init.signal = opts.signal;
  const r = await fetch(url, init);
  let data = {} as T;
  try {
    data = (await r.json()) as T;
  } catch {
    /* empty bodies are fine */
  }
  return { status: r.status, data };
}

export async function apiPostJson<T>(
  url: string,
  body: unknown,
  opts?: ApiRequestOptions,
): Promise<{ status: number; data: T }> {
  return apiSendJson<T>('POST', url, body, opts);
}

export async function apiPostJsonOrThrow<T>(
  url: string,
  body: unknown,
  opts?: ApiRequestOptions,
): Promise<T> {
  const { status, data } = await apiSendJson<T & { error?: string }>('POST', url, body, opts);
  if (status < 200 || status >= 300 || (data && typeof data === 'object' && 'error' in data && data.error)) {
    throw new Error((data && typeof data === 'object' && 'error' in data && data.error) || `request failed (${status})`);
  }
  return data as T;
}
