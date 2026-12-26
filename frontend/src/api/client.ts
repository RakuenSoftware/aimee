/** Shared runtime-web API helpers: safe CSRF token lookup and JSON/CSRF fetch. */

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

export async function apiGetJson<T>(url: string): Promise<T> {
  const r = await fetch(url, { headers: { 'X-CSRF-Token': getCsrf() } });
  return (await r.json()) as T;
}

export async function apiGetJsonOrThrow<T>(url: string, fallbackError?: string): Promise<T> {
  const r = await fetch(url, { headers: { 'X-CSRF-Token': getCsrf() } });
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
): Promise<{ status: number; data: T }> {
  const headers: Record<string, string> = { 'X-CSRF-Token': getCsrf() };
  if (body !== undefined) headers['Content-Type'] = 'application/json';
  const r = await fetch(url, {
    method,
    headers,
    body: body === undefined ? undefined : JSON.stringify(body),
  });
  let data = {} as T;
  try {
    data = (await r.json()) as T;
  } catch {
    /* empty bodies are fine */
  }
  return { status: r.status, data };
}

export async function apiPostJson<T>(url: string, body: unknown): Promise<{ status: number; data: T }> {
  return apiSendJson<T>('POST', url, body);
}

export async function apiPostJsonOrThrow<T>(url: string, body: unknown): Promise<T> {
  const { status, data } = await apiSendJson<T & { error?: string }>('POST', url, body);
  if (status < 200 || status >= 300 || (data && typeof data === 'object' && 'error' in data && data.error)) {
    throw new Error((data && typeof data === 'object' && 'error' in data && data.error) || `request failed (${status})`);
  }
  return data as T;
}
