import { isExactObject, isHexString, isNonEmptyUtf8, utf8Bytes } from './validate';

/** A durable host lifecycle observation. This is neither a tool execution
 * result nor permission to retry an effect whose completion was lost. */
export type ToolInterruption = {
  version: 1;
  source: { session_id: string; turn_id: string; sequence: string; event_id: string;
    actor: string; message_id: string; block_index: number; tool_id: string; name: string };
  owner: { owner_id: string; binding_sha256: string; epoch: string; containment_sha256: string } | { operator_cancel_event_id: string };
  terminal_sequence: string; outcome: 'unknown'; retry: 'explicit_permission_required';
};
export const toolInterruptionText = "The host lost this tool's completion result. Its effects are unknown; interruption does not prove that it failed or was cancelled. Do not repeat an effect without explicit user authorization.";
function positiveSequence(value: unknown): value is string {
  return typeof value === 'string' && /^[1-9][0-9]{0,18}$/.test(value) && BigInt(value) <= 9223372036854775807n;
}
export function validToolInterruption(value: unknown): value is ToolInterruption {
  if (!isExactObject(value, ['version', 'source', 'owner', 'terminal_sequence', 'outcome', 'retry']) ||
      value.version !== 1 || value.outcome !== 'unknown' || value.retry !== 'explicit_permission_required' ||
      !positiveSequence(value.terminal_sequence) ||
      !isExactObject(value.source, ['session_id', 'turn_id', 'sequence', 'event_id', 'actor', 'message_id', 'block_index', 'tool_id', 'name'])) return false;
  const source = value.source, owner = value.owner;
  const operator = isExactObject(owner, ['operator_cancel_event_id']);
  if (!(operator ? owner.operator_cancel_event_id === `operator-cancel:${source.turn_id}` :
      isExactObject(owner, ['owner_id', 'binding_sha256', 'epoch', 'containment_sha256']) &&
      isHexString(owner.owner_id, 32) && isHexString(owner.binding_sha256, 64) && isHexString(owner.containment_sha256, 64) &&
      (owner.epoch === '0' || isHexString(owner.epoch, 32)))) return false;
  if (!['session_id', 'turn_id'].every(key => isNonEmptyUtf8(source[key], 128)) || !isNonEmptyUtf8(source.actor, operator ? 159 : 128) ||
      !['event_id', 'message_id', 'tool_id', 'name'].every(key => isNonEmptyUtf8(source[key], 1024)) ||
      !positiveSequence(source.sequence) || !Number.isInteger(source.block_index) ||
      typeof source.block_index !== 'number' || source.block_index < 0 || source.block_index > 4095) return false;
  return utf8Bytes(JSON.stringify(value)) <= 8192;
}

/** Custody of a canonical closed-block snapshot. Browser admission authenticates
 * no process boundary; it only fences later lifecycle annotations to the same
 * durable host metadata. */
export type NativeOwner = { version: 1; harness: 'codex' | 'claude'; owner_id: string;
  binding_sha256: string; epoch: string; containment_sha256: string };
export function validNativeOwner(value: unknown): value is NativeOwner {
  return isExactObject(value, ['version', 'harness', 'owner_id', 'binding_sha256', 'epoch', 'containment_sha256']) &&
    value.version === 1 && (value.harness === 'codex' || value.harness === 'claude') &&
    isHexString(value.owner_id, 32) && isHexString(value.binding_sha256, 64) && isHexString(value.containment_sha256, 64) &&
    (value.epoch === '0' || isHexString(value.epoch, 32));
}

export const operatorCancelError = "Operator cancelled continuation; any in-flight tool effects remain unresolved until independently reconciled.";
