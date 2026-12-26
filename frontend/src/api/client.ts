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
