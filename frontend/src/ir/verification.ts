import { isExactObject, isHexString, isNonEmptyUtf8, utf8Bytes } from './validate';

/** Host verification metadata. Admission checks shape, never correctness or
 * permission to apply a lesson. It is not model-visible conversation content. */
export type VerificationStep = {
  name: string; command_sha256: string; ran: boolean; skipped: boolean;
  termination: 'exited'; exit_code: string;
};
export type VerificationProof = {
  version: 1; session_id: string; turn_id: string; actor: string;
  scope_kind: 'project'; scope_id: string; isolation: 'private_source_snapshot';
  snapshot_id: string; snapshot_commit: string; final_commit: string;
  snapshot_tree: string; final_tree: string; configuration_sha256: string;
  final_configuration_sha256: string; profile_sha256: string; completed: boolean;
  observed_at: string; steps: VerificationStep[];
};
const proofKeys = ['version', 'session_id', 'turn_id', 'actor', 'scope_kind', 'scope_id', 'isolation',
  'snapshot_id', 'snapshot_commit', 'final_commit', 'snapshot_tree', 'final_tree',
  'configuration_sha256', 'final_configuration_sha256', 'profile_sha256', 'completed', 'observed_at', 'steps'];
const stepKeys = ['name', 'command_sha256', 'ran', 'skipped', 'termination', 'exit_code'];
export function validVerificationProof(value: unknown): value is VerificationProof {
  if (!isExactObject(value, proofKeys) || value.version !== 1 ||
      !isNonEmptyUtf8(value.session_id, 256) || !isNonEmptyUtf8(value.turn_id, 256) || !isNonEmptyUtf8(value.actor, 256) ||
      value.scope_kind !== 'project' || !isNonEmptyUtf8(value.scope_id, 256) || value.isolation !== 'private_source_snapshot' ||
      !isHexString(value.snapshot_id, [32]) || !isHexString(value.snapshot_commit, [40, 64]) || !isHexString(value.final_commit, [40, 64]) ||
      !isHexString(value.snapshot_tree, [40, 64]) || !isHexString(value.final_tree, [40, 64]) ||
      !isHexString(value.configuration_sha256, [64]) || !isHexString(value.final_configuration_sha256, [64]) ||
      !isHexString(value.profile_sha256, [64]) || typeof value.completed !== 'boolean' || !isNonEmptyUtf8(value.observed_at, 64) ||
      !Array.isArray(value.steps) || value.steps.length < 1 || value.steps.length > 64) return false;
  const names = new Set<string>();
  for (const step of value.steps) {
    if (!isExactObject(step, stepKeys) || !isNonEmptyUtf8(step.name, 128) || names.has(step.name) || !isHexString(step.command_sha256, [64]) ||
        typeof step.ran !== 'boolean' || typeof step.skipped !== 'boolean' || step.termination !== 'exited' ||
        typeof step.exit_code !== 'string' || !/^(0|[1-9][0-9]{0,2})$/.test(step.exit_code) || Number(step.exit_code) > 255) return false;
    names.add(step.name);
  }
  return utf8Bytes(JSON.stringify(value)) <= 65536;
}
