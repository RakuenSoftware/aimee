const textEncoder = new TextEncoder();

export function encodeUtf8(value: string): Uint8Array {
  return textEncoder.encode(value);
}

export function utf8Bytes(value: string): number {
  return textEncoder.encode(value).length;
}

export function isExactObject(value: unknown, keys: readonly string[]): value is Record<string, unknown> {
  if (!value || typeof value !== 'object' || Array.isArray(value)) return false;
  const objKeys = Object.keys(value);
  return objKeys.length === keys.length && objKeys.every(key => keys.includes(key));
}

export function isNonEmptyUtf8(value: unknown, maxBytes: number): value is string {
  return typeof value === 'string' && value.length > 0 && !value.includes('\0') && utf8Bytes(value) <= maxBytes;
}

export function isHexString(value: unknown, sizes: number | readonly number[]): value is string {
  if (typeof value !== 'string') return false;
  const okLen = typeof sizes === 'number' ? value.length === sizes : sizes.includes(value.length);
  return okLen && /^[0-9a-f]+$/.test(value);
}

export async function sha256Hex(raw: string): Promise<string> {
  const digest = await crypto.subtle.digest('SHA-256', encodeUtf8(raw));
  return Array.from(new Uint8Array(digest), byte => byte.toString(16).padStart(2, '0')).join('');
}
