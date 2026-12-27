import { ExactJSONNumber, parseJSON, stringifyJSON } from './json';
import { validNativeOwner, validToolInterruption, operatorCancelError, type NativeOwner, type ToolInterruption } from './interruption';
import { validVerificationProof, type VerificationProof } from './verification';
import { validImportHistory, type ImportHistory, type ImportObservation } from './importReport';
/** Canonical session projection. No native provider/harness protocol is accepted
 * here. Live delivery and durable replay use exactly the same reducer. */
export type Block = {
  type: 'text' | 'thinking' | 'tool_use' | 'tool_result' | 'image' | 'document';
  text?: string;
  signature?: string;
  thinking_binding?: string;
  thinking_id?: string;
  encrypted_content?: string;
  redacted_content?: string;
  cache_control?: string;
  cache_ttl?: string;
  message_group?: number;
  tool_id?: string;
  name?: string;
  namespace?: string;
  input?: unknown;
  content?: unknown;
  is_error?: boolean;
  media_type?: string;
  media_ref?: string;
  context?: Record<string, unknown>;
  input_attachment?: {
    schema_version: number; kind: string; operation_uuid: string; text_sha256: string; opaque: string;
  };
};
export type Message = { role: string; blocks: Block[]; content_scalar?: boolean };
/** Provider diagnostics only; grants no permission or retry authority. */
export type RefusalDetails = { category: string | null; explanation: string | null };
export type Delta = {
  type: 'TURN_START' | 'BLOCK_START' | 'BLOCK_DELTA' | 'BLOCK_STOP' | 'TURN_STOP' | 'ERROR';
  block_id?: number;
  message_group?: number;
  kind?: Block['type'];
  tool_id?: string;
  name?: string;
  text_delta?: string;
  signature_delta?: string;
  thinking_id?: string;
  encrypted_content?: string;
  redacted_content?: string;
  namespace?: string;
  input?: Record<string, unknown>;
  tool_args_delta?: string;
  stop_reason?: string;
  raw_stop_reason?: string;
  refusal?: RefusalDetails | null;
  usage_in?: number;
  usage_out?: number;
  usage_cache_read?: number;
  usage_cache_write?: number;
  usage_reasoning?: number;
  error_message?: string;
};
export type ProjectionReport = { model: string; boundary: 'request' | 'response'; omitted_reasoning_blocks: number; omitted_opaque_state_blocks: number; omitted_cache_controls?: number; omitted_request_controls?: number; omitted_empty_messages?: number; host_context_blocks_as_text?: number; history_messages_as_text?: number; unverified_external_tool_reports?: number };
export type ExecutionStatus = 'running' | 'completed' | 'failed' | 'cancelled';
/** Host custody metadata. Browser schema admission grants no execution authority. */
export type DelegateLearningBinding = {
  version: 1; job_id: string; scope_kind: 'project'; scope_id: string;
  agent: string; provider: string; model: string;
};
export type ChildExecution = { session_id: string; turn_id: string; role: string; status: ExecutionStatus; learning_binding?: DelegateLearningBinding };
export type SessionEvent =
  | { kind: 'tool_interruption'; payload: ToolInterruption }
  | { kind: 'native_compaction'; payload: { harness: 'codex' | 'claude' } }
  | { kind: 'native_checkpoint'; payload: { scope: string; context_digest: string; prefix_digest: string; harness: 'codex' | 'claude'; native_id: string; claim: string; message_count: number } }
  | { kind: 'replay_proof'; payload: { scope: string; block_digest: string; wire: 'anthropic' | 'responses'; thinking_binding?: string } }
  | { kind: 'child_execution'; payload: ChildExecution }
  | { kind: 'projection'; payload: ProjectionReport }
  | { kind: 'history'; payload: ImportHistory | { scope: string; phase: 'message' | 'commit'; index?: number; count?: number; message?: Message } }
  | { kind: 'message'; message_id: string; payload: Message; role?: string; native_owner?: NativeOwner; partial?: true }
  | { kind: 'delta'; message_id: string; role: string; payload: Delta }
  | { kind: 'execution'; payload: { status: 'running' | 'completed' | 'failed' | 'cancelled'; error?: string; verification_proofs?: VerificationProof[] } }
  | { kind: 'control_request' | 'control_response'; request_id: string;
      control_kind: string; payload: Record<string, unknown> };
export type Envelope = {
  version: 1; session_id: string; sequence: string; event_id: string;
  turn_id: string; actor: string; event: SessionEvent;
};
export type ProjectedMessage = Message & {
  /** Display identity only; canonical Original input bytes remain unchanged. */
  originalInput?: boolean;
  id: string; turn: string; complete: boolean;
  argumentFragments: Record<number, string>;
  stoppedBlocks: number[];
  error?: string;
  nativeOwner?: NativeOwner;
  ownedBlockCount?: number;
  partial?: boolean;
  awaitingStop?: boolean;
  cancelled?: boolean;
  stopReason?: string;
  nativeStopReason?: string;
  refusal?: RefusalDetails | null;
  usage?: { input: number; output: number; cacheRead?: number; cacheWrite?: number; reasoning?: number };
};
export type Control = {
  kind: string; request: Record<string, unknown>; response?: Record<string, unknown>;
  requestedBy: string; resolvedBy?: string; turn: string; closed?: boolean;
};
export type SessionState = {
  session: string; sequence: string; messages: ProjectedMessage[];
  controls: Record<string, Control>; activeTurns: string[]; errors: string[];
  errorOrigins?: Record<number, { turn: string; sequence: string; terminal: boolean }>;
  projections: (ProjectionReport & { id: string; turn: string })[];
  children: Record<string, ChildExecution>;
  executions: Record<string, 'running' | 'completed' | 'failed' | 'cancelled'>;
  toolSources: Record<string, { sequence: string; event_id: string; turn: string; actor: string; owner?: NativeOwner; call?: Block }>;
  terminalSources: Record<string, { sequence: string; actor: string; event_id: string; status: string; error?: string }>;
  toolInterruptions: Record<string, ToolInterruption & { id: string }>;
  importReports: ImportObservation[];
  pendingArchives: Record<string, { actor: string; chunks: string[] }>;
};
export function emptySession(session: string): SessionState {
  return { session, sequence: '0', messages: [], controls: {}, activeTurns: [], errors: [], projections: [], executions: {}, children: {}, toolSources: {}, terminalSources: {}, toolInterruptions: {}, importReports: [], pendingArchives: {} };
}
function sequence(value: string): bigint {
  if (typeof value !== 'string' || !/^(0|[1-9][0-9]*)$/.test(value)) throw new Error('Invalid session sequence');
  return BigInt(value);
}
const kinds = new Set(['text', 'thinking', 'tool_use', 'tool_result', 'image', 'document']);
const textEncoder = new TextEncoder();
function nonempty(value: unknown): value is string {
  return typeof value === 'string' && value.length > 0;
}
function validInputAttachment(value: unknown): value is NonNullable<Block['input_attachment']> {
  if (!value || typeof value !== 'object' || Array.isArray(value)) return false;
  const a = value as Record<string, unknown>;
  return Object.keys(a).length === 5 && a.schema_version === 1 && a.kind === 'host.original-input.v1' &&
    typeof a.operation_uuid === 'string' && /^[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}$/.test(a.operation_uuid) &&
    a.operation_uuid !== '00000000-0000-0000-0000-000000000000' &&
    typeof a.text_sha256 === 'string' && /^[0-9a-f]{64}$/.test(a.text_sha256) &&
    nonempty(a.opaque) && textEncoder.encode(a.opaque).length <= 262144;
}
function validRefusalDetails(value: unknown): value is RefusalDetails {
  if (!value || typeof value !== 'object' || Array.isArray(value)) return false;
  const details = value as Record<string, unknown>;
  if (Object.keys(details).length !== 2 || !Object.prototype.hasOwnProperty.call(details, 'category') || !Object.prototype.hasOwnProperty.call(details, 'explanation')) return false;
  if (!([['category', 64], ['explanation', 4096]] as const).every(([key, limit]) =>
    details[key] === null || (typeof details[key] === 'string' && !details[key].includes('\0') && textEncoder.encode(details[key]).length <= limit))) return false;
  try { stringifyJSON(details); return true; } catch { return false; }
}

function validDelegateLearningBinding(value: unknown): value is DelegateLearningBinding {
  if (!value || typeof value !== 'object' || Array.isArray(value)) return false;
  const binding = value as Record<string, unknown>;
  const fields = ['version', 'job_id', 'scope_kind', 'scope_id', 'agent', 'provider', 'model'];
  if (Object.keys(binding).length !== fields.length || !Object.keys(binding).every(key => fields.includes(key)) ||
      binding.version !== 1 || binding.scope_kind !== 'project' || typeof binding.job_id !== 'string' ||
      !/^[1-9][0-9]{0,9}$/.test(binding.job_id) || BigInt(binding.job_id) > 2147483647n) return false;
  return (['scope_id', 'agent', 'provider', 'model'] as const).every((key, index) => {
    const field = binding[key];
    return typeof field === 'string' && field.length > 0 && !field.includes('\0') &&
      textEncoder.encode(field).length <= [256, 63, 127, 255][index];
  });
}
/** Compare canonical JSON values without rounding opaque decimals or treating
 * object member order as content. Undefined projection-only fields are omitted
 * just as they are on the canonical wire. */
function sameJSON(left: unknown, right: unknown): boolean {
  if (left === right) return true;
  if (left instanceof ExactJSONNumber || right instanceof ExactJSONNumber)
    return left instanceof ExactJSONNumber && right instanceof ExactJSONNumber && left.token === right.token;
  if (!left || !right || typeof left !== 'object' || typeof right !== 'object') return false;
  if (Array.isArray(left) || Array.isArray(right))
    return Array.isArray(left) && Array.isArray(right) && left.length === right.length && left.every((value, index) => sameJSON(value, right[index]));
  const a = left as Record<string, unknown>, b = right as Record<string, unknown>;
  const keys = Object.keys(a).filter(key => a[key] !== undefined);
  return keys.length === Object.keys(b).filter(key => b[key] !== undefined).length &&
    keys.every(key => Object.prototype.hasOwnProperty.call(b, key) && sameJSON(a[key], b[key]));
}
function sameClosedBlock(previous: Block | undefined, current: Block): boolean {
  if (!previous || previous.type !== current.type) return false;
  if (previous.type === 'tool_use')
    return (['tool_id', 'name', 'namespace', 'input'] as const).every(key => sameJSON(previous[key], current[key]));
  // Final host classification/replay may add context or a reasoning binding.
  // Original text, signature and opaque reasoning state remain immutable.
  return Object.entries(previous).every(([key, value]) => key === 'context' || key === 'thinking_binding' ||
    value === undefined || sameJSON(value, current[key as keyof Block]));
}
function validateBlock(block: Block): void {
  if (block?.message_group !== undefined && (!Number.isInteger(block.message_group) || block.message_group < 1 || block.message_group > 4096))
    throw new Error('Invalid message group');
  if (!block || !kinds.has(block.type)) throw new Error('Unsupported canonical block');
  if (block.input_attachment !== undefined && (block.type !== 'text' || !validInputAttachment(block.input_attachment)))
    throw new Error('Invalid original input attachment');
  if ((block.type === 'text' || block.type === 'thinking') && typeof block.text !== 'string')
    throw new Error('Text block requires text');
  if (block.thinking_binding !== undefined && (block.type !== 'thinking' || typeof block.thinking_binding !== 'string' ||
      !/^ap1:[0-9a-f]{64}:[0-9a-f]{64}:[0-9a-f]{64}$/.test(block.thinking_binding))) throw new Error('Invalid thinking replay binding');
  if (block.signature !== undefined && typeof block.signature !== 'string')
    throw new Error('Invalid thinking signature');
  for (const field of ['thinking_id', 'encrypted_content', 'redacted_content', 'cache_control', 'cache_ttl'] as const) {
    if (block[field] !== undefined && typeof block[field] !== 'string')
      throw new Error(`Invalid block ${field}`);
  }
  if ((block.type === 'tool_use' || block.type === 'tool_result') && !nonempty(block.tool_id))
    throw new Error('Tool block requires tool_id');
  if (block.type === 'tool_use' && !nonempty(block.name)) throw new Error('Tool use requires name');
  if (block.is_error !== undefined && typeof block.is_error !== 'boolean')
    throw new Error('Invalid tool result status');
  if ((block.type === 'image' || block.type === 'document') &&
      (!nonempty(block.media_ref) || (block.media_type !== undefined && !nonempty(block.media_type)))) throw new Error('Invalid media reference');
}
export function validateHistoryMessage(value: unknown): asserts value is Message {
  const message = value as Message;
  if (!message || !['system', 'developer', 'user', 'assistant', 'tool'].includes(message.role) || !Array.isArray(message.blocks) ||
      Object.keys(message).some(key => !['role', 'blocks', 'content_scalar'].includes(key)) ||
      message.content_scalar !== undefined && typeof message.content_scalar !== 'boolean') throw new Error('Invalid imported canonical message');
  stringifyJSON(message);
  message.blocks.forEach(validateBlock);
}
export function reduceSession(state: SessionState, envelope: Envelope): SessionState {
  if (envelope.version !== 1 || envelope.session_id !== state.session || !nonempty(envelope.event_id) ||
      !nonempty(envelope.turn_id) || !nonempty(envelope.actor)) throw new Error('Invalid session envelope');
  const nextSequence = sequence(envelope.sequence);
  const previousSequence = sequence(state.sequence);
  if (nextSequence <= previousSequence) return state; // exact durable replay cursor
  if (nextSequence !== previousSequence + 1n) throw new Error('Session replay gap');
  const event = envelope.event;
  const next: SessionState = { ...state, sequence: envelope.sequence };
  const execution = state.executions[envelope.turn_id];
  if (execution && execution !== 'running' &&
      (event.kind === 'message' || event.kind === 'delta' || event.kind === 'control_request'))
    throw new Error('Content follows execution completion');
  switch (event.kind) {
    case 'tool_interruption': {
      const receipt = event.payload;
      if (Object.keys(event).length !== 2 || !validToolInterruption(receipt))
        throw new Error('Invalid tool interruption');
      const source = receipt.source;
      const key = toolBlockKey({ id: source.message_id }, source.block_index);
      const recorded = state.toolSources[key];
      const terminal = state.terminalSources[source.turn_id];
      const message = state.messages.find(message => message.id === source.message_id);
      const block = message?.blocks[source.block_index];
      const operatorOwner = 'operator_cancel_event_id' in receipt.owner ? receipt.owner : undefined;
      const operator = !!operatorOwner;
      const nativeReceiptOwner = 'owner_id' in receipt.owner ? receipt.owner : undefined;
      const ownerMatches = operator
        ? !recorded?.owner && !!recorded?.call && !!block && sameClosedBlock(recorded.call, block) &&
          !!terminal && terminal.event_id === operatorOwner!.operator_cancel_event_id &&
          terminal.status === 'cancelled' && terminal.error === operatorCancelError &&
          envelope.event_id === `operator-interruption:${source.turn_id}:${source.sequence}:${source.block_index}`
        : !!recorded?.owner && (['owner_id', 'binding_sha256', 'epoch', 'containment_sha256'] as const)
          .every(field => recorded.owner![field] === nativeReceiptOwner?.[field]);
      if (source.session_id !== envelope.session_id || source.turn_id !== envelope.turn_id || source.actor !== envelope.actor ||
          !recorded || recorded.sequence !== source.sequence || recorded.event_id !== source.event_id ||
          recorded.turn !== source.turn_id || recorded.actor !== source.actor ||
          !ownerMatches ||
          !terminal || terminal.sequence !== receipt.terminal_sequence || terminal.actor !== source.actor ||
          sequence(source.sequence) >= sequence(receipt.terminal_sequence) || sequence(receipt.terminal_sequence) >= nextSequence ||
          message?.role !== 'assistant' || message.turn !== source.turn_id || block?.type !== 'tool_use' ||
          block.tool_id !== source.tool_id || block.name !== source.name)
        throw new Error('Tool interruption has no matching source and terminal');
      if (state.toolInterruptions[key] || toolResults(state).byCall.has(key))
        throw new Error('Tool interruption already has a completion observation');
      // Preserve the original call, execution status and closed controls. This
      // receipt adds only an unknown-outcome annotation, never a tool result.
      next.toolInterruptions = { ...state.toolInterruptions, [key]: { ...receipt, id: envelope.event_id } };
      return next;
    }
    case 'native_compaction': {
      if (Object.keys(event.payload).length !== 1 || !['codex', 'claude'].includes(event.payload.harness))
        throw new Error('Invalid native compaction observation');
      return next;
    }
    case 'native_checkpoint': {
      const checkpoint = event.payload;
      if (!Object.keys(checkpoint).every(key => ['scope', 'context_digest', 'prefix_digest', 'harness', 'native_id', 'claim', 'message_count'].includes(key)) ||
          ![checkpoint.scope, checkpoint.context_digest, checkpoint.prefix_digest].every(value => typeof value === 'string' && /^[0-9a-f]{64}$/.test(value)) ||
          typeof checkpoint.claim !== 'string' || !/^[0-9a-f]{32}$/.test(checkpoint.claim) ||
          !['codex', 'claude'].includes(checkpoint.harness) || !nonempty(checkpoint.native_id) || textEncoder.encode(checkpoint.native_id).length > 1024 ||
          !Number.isInteger(checkpoint.message_count) || checkpoint.message_count < 1 || checkpoint.message_count > 4096)
        throw new Error('Invalid native cache checkpoint');
      return next; // host cache metadata advances the cursor, never model content
    }
    case 'replay_proof': {
      const proof = event.payload;
      if (typeof proof.scope !== 'string' || typeof proof.block_digest !== 'string' ||
          !Object.keys(proof).every(key => ['scope', 'block_digest', 'wire', 'thinking_binding'].includes(key)) ||
          !/^[0-9a-f]{64}$/.test(proof.scope) || !/^[0-9a-f]{64}$/.test(proof.block_digest) ||
          !(proof.wire === 'responses' ? proof.thinking_binding === undefined :
            proof.wire === 'anthropic' && typeof proof.thinking_binding === 'string' &&
            /^ap1:[0-9a-f]{64}:[0-9a-f]{64}:[0-9a-f]{64}$/.test(proof.thinking_binding)))
        throw new Error('Invalid native replay proof');
      return next; // advance the durable cursor without creating model content
    }
    case 'child_execution': {
      const child = event.payload;
      if (!Object.keys(child).every(key => ['session_id', 'turn_id', 'role', 'status', 'learning_binding'].includes(key)) ||
          (Object.prototype.hasOwnProperty.call(child, 'learning_binding') && !validDelegateLearningBinding(child.learning_binding)) ||
          ![child.session_id, child.turn_id, child.role].every(value => nonempty(value) && textEncoder.encode(value).length <= 127) ||
          child.session_id === state.session || !['running', 'completed', 'failed', 'cancelled'].includes(child.status))
        throw new Error('Invalid child execution reference');
      const key = `${child.session_id}:${child.turn_id}`;
      const previous = state.children?.[key];
      if (previous && (previous.role !== child.role || previous.status !== 'running' && previous.status !== child.status))
        throw new Error('Child execution identity or terminal status changed');
      next.children = { ...(state.children ?? {}), [key]: { ...child } };
      return next;
    }
    case 'projection': {
      const report = event.payload;
      if (!nonempty(report.model) || (report.boundary !== 'request' && report.boundary !== 'response') || !Number.isSafeInteger(report.omitted_reasoning_blocks) || report.omitted_reasoning_blocks < 0 ||
          !Number.isSafeInteger(report.omitted_cache_controls ?? 0) || (report.omitted_cache_controls ?? 0) < 0 ||
          (report.omitted_empty_messages !== undefined && (!Number.isSafeInteger(report.omitted_empty_messages) || report.omitted_empty_messages < 0 || report.omitted_empty_messages > 4096)) ||
          (report.omitted_request_controls !== undefined && (!Number.isSafeInteger(report.omitted_request_controls) || report.omitted_request_controls < 0 || report.omitted_request_controls > 4096)) ||
          (report.host_context_blocks_as_text !== undefined && (!Number.isSafeInteger(report.host_context_blocks_as_text) || report.host_context_blocks_as_text < 0 || report.host_context_blocks_as_text > 4096)) ||
          (report.history_messages_as_text !== undefined && (!Number.isSafeInteger(report.history_messages_as_text) || report.history_messages_as_text < 0 || report.history_messages_as_text > 4096)) ||
          (report.unverified_external_tool_reports !== undefined && (!Number.isSafeInteger(report.unverified_external_tool_reports) || report.unverified_external_tool_reports < 0 || report.unverified_external_tool_reports > 4096)) ||
          (report.omitted_reasoning_blocks === 0 && (report.omitted_cache_controls ?? 0) === 0 && (report.omitted_request_controls ?? 0) === 0 && (report.omitted_empty_messages ?? 0) === 0 &&
            (report.host_context_blocks_as_text ?? 0) === 0 && (report.history_messages_as_text ?? 0) === 0 && (report.unverified_external_tool_reports ?? 0) === 0) ||
          !Number.isSafeInteger(report.omitted_opaque_state_blocks) || report.omitted_opaque_state_blocks < 0 ||
          report.omitted_opaque_state_blocks > report.omitted_reasoning_blocks) throw new Error('Invalid projection report');
      next.projections = [...(state.projections ?? []), { ...report, id: envelope.event_id, turn: envelope.turn_id }];
      return next;
    }
    case 'history': {
      const history = event.payload;
      const imported = state.importReports?.find(item => item.turn === envelope.turn_id && item.checkpoint);
      if (imported && (history.phase === 'message' || history.phase === 'message_fragment' || history.phase === 'commit')) {
        if (imported.actor !== envelope.actor || imported.scope !== history.scope || imported.checkpoint!.committed)
          throw new Error('Imported checkpoint owner or scope mismatch');
        const checkpoint = imported.checkpoint!;
        const entries = [...checkpoint.entries];
        const last = entries[entries.length - 1];
        const partial = last && 'parts' in last && last.parts.length < last.count;
        let bytes = checkpoint.bytes;
        if (history.phase === 'message_fragment') {
          if (!Object.keys(event).every(key => ['kind', 'payload'].includes(key)) || !validImportHistory(history)) throw new Error('Invalid imported fragment');
          const fragment = history.fragment;
          if (fragment.message_index !== entries.length - (partial ? 1 : 0) ||
              (partial ? fragment.part_index !== last.parts.length || fragment.message_sha256 !== last.sha256 || fragment.part_count !== last.count : fragment.part_index !== 0))
            throw new Error('Imported fragment order mismatch');
          const entry = { parts: [...(partial ? last.parts : []), fragment.text], sha256: fragment.message_sha256, count: fragment.part_count };
          if (partial) entries[entries.length - 1] = entry; else entries.push(entry);
          bytes += textEncoder.encode(fragment.text).length;
        } else if (history.phase === 'message') {
          if (partial || (history.index ?? 0) !== entries.length || !history.message) throw new Error('Imported message order mismatch');
          validateHistoryMessage(history.message);
          entries.push({ message: history.message });
          bytes += textEncoder.encode(stringifyJSON(history.message)).length;
        } else if (partial || history.count !== entries.length || history.count !== imported.report.imported_messages)
          throw new Error('Imported checkpoint count mismatch');
        if (bytes > 16777216 || entries.length > imported.report.imported_messages) throw new Error('Imported checkpoint budget exceeded');
        next.importReports = state.importReports.map(item => item === imported ? { ...item, checkpoint: { entries, bytes, committed: history.phase === 'commit' } } : item);
        return next;
      }
      if (history.phase === 'message_fragment') {
        if (!Object.keys(event).every(key => ['kind', 'payload'].includes(key)) || !validImportHistory(history))
          throw new Error('Invalid history message fragment');
        // Host-only checkpoint fragments are prompt metadata, never observations or controls.
        return next;
      }
      if (history.phase === 'archive' || history.phase === 'import_report') {
        if (!Object.keys(event).every(key => ['kind', 'payload'].includes(key)) || !validImportHistory(history))
          throw new Error('Invalid history import metadata');
        const pending = state.pendingArchives?.[envelope.turn_id];
        if (history.phase === 'archive') {
          if (history.index !== (pending?.chunks.length ?? 0) || pending && pending.actor !== envelope.actor ||
              state.importReports?.some(report => report.turn === envelope.turn_id)) throw new Error('Invalid archive chunk order');
          next.pendingArchives = { ...(state.pendingArchives ?? {}), [envelope.turn_id]: { actor: envelope.actor, chunks: [...(pending?.chunks ?? []), history.archive_text] } };
        } else {
          const report = history.import_report;
          if (state.importReports?.some(report => report.turn === envelope.turn_id) ||
              (report.outcome === 'archived' ? !pending || pending.actor !== envelope.actor || pending.chunks.length !== report.archive_chunks : !!pending))
            throw new Error('Incomplete history archive');
          next.importReports = [...(state.importReports ?? []), { id: envelope.event_id, turn: envelope.turn_id, actor: envelope.actor,
            scope: history.scope, report: { ...report }, ...(['exact', 'normalized'].includes(report.outcome) ? { checkpoint: { entries: [], committed: false, bytes: 0 } } : {}), ...(pending ? { chunks: pending.chunks } : {}) }];
          next.pendingArchives = { ...(state.pendingArchives ?? {}) };
          delete next.pendingArchives[envelope.turn_id];
        }
        return next;
      }
      if (!nonempty(history.scope) || (history.phase !== 'message' && history.phase !== 'commit'))
        throw new Error('Invalid history checkpoint');
      if (history.phase === 'message') {
        if (!Number.isSafeInteger(history.index ?? 0) || (history.index ?? 0) < 0 || !history.message ||
            !nonempty(history.message.role) || !Array.isArray(history.message.blocks))
          throw new Error('Invalid history checkpoint message');
        if (history.message.content_scalar !== undefined && typeof history.message.content_scalar !== 'boolean') throw new Error('Invalid content form');
        history.message.blocks.forEach(validateBlock);
      } else if (!Number.isSafeInteger(history.count ?? 0) || (history.count ?? 0) < 0)
        throw new Error('Invalid history checkpoint count');
      // Host prompt checkpoints advance the same cursor, without duplicating
      // the immutable observation timeline or exposing child prompts there.
      return next;
    }
    case 'message': {
      if (!nonempty(event.message_id) || !nonempty(event.payload.role) || !Array.isArray(event.payload.blocks) || event.payload.blocks.length > 4096)
        throw new Error('Invalid canonical message');
      if (event.payload.content_scalar !== undefined && typeof event.payload.content_scalar !== 'boolean') throw new Error('Invalid content form');
      event.payload.blocks.forEach(validateBlock);
      // Atomic Original input batches deliberately retain the local name
      // "user" for immutable operation replay. Scope only this legacy display
      // identity by its canonical turn; never alter the event or source bytes.
      const originalInput = event.message_id === 'user' && event.payload.role === 'user' &&
        event.payload.blocks.length === 1 && event.payload.blocks[0].type === 'text' &&
        validInputAttachment(event.payload.blocks[0].input_attachment);
      const messageId = originalInput ? `${envelope.turn_id}:user` : event.message_id;
      if (event.message_id === 'user' && state.messages.some(m => originalInput ? m.id === 'user' : m.originalInput))
        throw new Error('Message identity changed');
      if (originalInput && state.messages.some(m => m.originalInput && m.turn !== envelope.turn_id &&
          m.blocks[0].input_attachment?.operation_uuid === event.payload.blocks[0].input_attachment?.operation_uuid))
        throw new Error('Original input identity changed');
      if (Object.prototype.hasOwnProperty.call(event, 'native_owner') && !validNativeOwner(event.native_owner) ||
          Object.prototype.hasOwnProperty.call(event, 'partial') && (event.partial !== true || !event.native_owner))
        throw new Error('Invalid native snapshot owner');
      const owner = event.native_owner;
      const previous = state.messages.find(message => message.id === messageId);
      if (previous && (originalInput || previous.originalInput) &&
          (!originalInput || !previous.originalInput || !sameJSON(previous.blocks, event.payload.blocks) ||
            previous.content_scalar !== event.payload.content_scalar))
        throw new Error('Original input identity changed');
      if (previous?.nativeOwner && (!owner || !sameJSON(owner, previous.nativeOwner)))
        throw new Error('Native snapshot owner changed');
      if (owner) {
        if (!Object.keys(event).every(key => ['kind', 'message_id', 'payload', 'role', 'native_owner', 'partial'].includes(key)))
          throw new Error('Invalid native snapshot owner');
        // The shared C/Go contract permits the redundant outer role only when
        // it is omitted/empty or agrees with the typed payload. Keep original
        // canonical source bytes and all custody checks intact.
        if (Object.prototype.hasOwnProperty.call(event, 'role') &&
            (typeof event.role !== 'string' || event.role !== '' && event.role !== event.payload.role))
          throw new Error('Invalid native snapshot role');
        if (event.payload.role !== 'assistant' && event.payload.role !== 'tool')
          throw new Error('Native snapshot requires an assistant or tool message');
        if (event.partial && (event.payload.role !== 'assistant' || event.payload.blocks.length === 0))
          throw new Error('Invalid native partial snapshot');
        const protectedCount = previous?.ownedBlockCount ?? 0;
        if (event.payload.blocks.length < protectedCount || previous && event.payload.blocks.some((block, index) =>
          (index < protectedCount || previous.stoppedBlocks.includes(index)) && !sameClosedBlock(previous.blocks[index], block)))
          throw new Error('Native snapshot changed a closed block');
        next.toolSources = { ...state.toolSources };
        event.payload.blocks.forEach((block, index) => {
          if (block.type !== 'tool_use') return;
          const key = toolBlockKey({ id: event.message_id }, index);
          if (!next.toolSources[key]?.owner) next.toolSources[key] = { sequence: envelope.sequence, event_id: envelope.event_id,
            turn: envelope.turn_id, actor: envelope.actor, owner: { ...owner } };
        });
      }
      if (!owner && event.payload.role === 'assistant') {
        next.toolSources = { ...state.toolSources };
        for (const key of Object.keys(next.toolSources))
          if (JSON.parse(key)[0] === event.message_id && !next.toolSources[key].owner) delete next.toolSources[key];
        event.payload.blocks.forEach((block, index) => {
          if (block.type !== 'tool_use') return;
          next.toolSources[toolBlockKey({ id: event.message_id }, index)] = {
            sequence: envelope.sequence, event_id: envelope.event_id, turn: envelope.turn_id, actor: envelope.actor,
            call: parseJSON(stringifyJSON(block)!) as Block,
          };
        });
      }
      const message: ProjectedMessage = { ...event.payload, id: messageId,
        ...(originalInput ? { originalInput: true } : {}),
        turn: envelope.turn_id, complete: !event.partial, awaitingStop: false, argumentFragments: {}, stoppedBlocks: event.payload.blocks.map((_, index) => index),
        ...(owner ? { nativeOwner: { ...owner }, ownedBlockCount: event.payload.blocks.length, partial: !!event.partial } : {}) };
      const index = state.messages.findIndex(m => m.id === messageId);
      if (index >= 0) {
        if (state.messages[index].role !== message.role || state.messages[index].turn !== message.turn)
          throw new Error('Message identity changed');
        const previous = state.messages[index];
        if (event.partial) {
          message.blocks = [...event.payload.blocks, ...previous.blocks.slice(event.payload.blocks.length)];
          message.argumentFragments = { ...previous.argumentFragments };
          message.stoppedBlocks = [...new Set([...previous.stoppedBlocks, ...message.stoppedBlocks])];
        }
        // A complete block snapshot inside a started model turn still awaits
        // TURN_STOP, which owns stop reason and usage. Standalone messages and
        // snapshots after TURN_STOP are already complete.
        message.awaitingStop = previous.awaitingStop;
        message.complete = event.partial ? previous.complete : !previous.awaitingStop;
        message.usage = previous.usage;
        message.stopReason = previous.stopReason;
        message.nativeStopReason = previous.nativeStopReason;
        if (previous.refusal !== undefined) message.refusal = previous.refusal;
        message.error = previous.error;
        message.cancelled = previous.cancelled;
        next.messages = state.messages.map((m, i) => i === index ? message : m);
      } else next.messages = [...state.messages, message];
      return next;
    }
    case 'delta': {
      if (event.message_id === 'user' && state.messages.some(m => m.originalInput))
        throw new Error('Message identity changed');
      if (!nonempty(event.message_id) || !nonempty(event.role)) throw new Error('Delta requires message identity');
      const d = event.payload;
      if (d.refusal !== undefined && (d.type !== 'TURN_STOP' || (d.refusal !== null &&
          (d.stop_reason !== 'content_filter' || !validRefusalDetails(d.refusal))))) throw new Error('Invalid provider refusal metadata');
      const index = state.messages.findIndex(m => m.id === event.message_id);
      if (d.message_group !== undefined && (!Number.isInteger(d.message_group) || d.message_group < 1 || d.message_group > 4096 || d.type !== 'BLOCK_START' || d.kind !== 'text')) throw new Error('Invalid authored message group');
      for (const key of ['thinking_id', 'encrypted_content'] as const) {
        if (d[key] !== undefined && (typeof d[key] !== 'string' || d.kind !== 'thinking' ||
          !['BLOCK_START', 'BLOCK_DELTA'].includes(d.type))) throw new Error('Invalid opaque thinking metadata');
      }
      if (d.type === 'ERROR') {
        const error = d.error_message || 'Runtime error';
        next.errors = [...state.errors, error];
        next.errorOrigins = { ...state.errorOrigins, [state.errors.length]: { turn: envelope.turn_id, sequence: envelope.sequence, terminal: false } };
        if (index >= 0) {
          const message = state.messages[index];
          if (message.role !== event.role || message.turn !== envelope.turn_id)
            throw new Error('Delta changed message identity');
          next.messages = state.messages.map((m, i) => i === index ? { ...m, complete: true, awaitingStop: false, error } : m);
        }
        return next;
      }
      if (d.type === 'TURN_START') {
        if (index >= 0) throw new Error('Duplicate message start');
        if (index < 0) next.messages = [...state.messages, { id: event.message_id,
          turn: envelope.turn_id, role: event.role, blocks: [], complete: false, awaitingStop: true,
          argumentFragments: {}, stoppedBlocks: [] }];
        return next;
      }
      if (index < 0) throw new Error('Delta precedes message start');
      const previous = state.messages[index];
      if (previous.role !== event.role || previous.turn !== envelope.turn_id)
        throw new Error('Delta changed message identity');
      if (previous.complete) throw new Error('Delta follows message completion');
      const message = { ...previous, blocks: [...previous.blocks],
        argumentFragments: { ...previous.argumentFragments }, stoppedBlocks: [...previous.stoppedBlocks] };
      next.messages = state.messages.map((m, i) => i === index ? message : m);
      if (d.type === 'TURN_STOP') {
        if (message.stoppedBlocks.length !== message.blocks.length)
          throw new Error('Message has open blocks');
        for (const value of [d.usage_in, d.usage_out, d.usage_cache_read, d.usage_cache_write, d.usage_reasoning]) {
          if (value !== undefined && (!Number.isSafeInteger(value) || value < 0))
            throw new Error('Invalid model usage');
        }
        message.usage = [d.usage_in, d.usage_out, d.usage_cache_read, d.usage_cache_write, d.usage_reasoning].some(value => value !== undefined) ? { input: d.usage_in || 0, output: d.usage_out || 0,
          ...(d.usage_cache_read !== undefined ? { cacheRead: d.usage_cache_read } : {}),
          ...(d.usage_cache_write !== undefined ? { cacheWrite: d.usage_cache_write } : {}),
          ...(d.usage_reasoning !== undefined ? { reasoning: d.usage_reasoning } : {}) } : undefined;
        message.stopReason = d.stop_reason;
        message.nativeStopReason = d.raw_stop_reason;
        if (d.refusal !== undefined) message.refusal = d.refusal === null ? null : { ...d.refusal };
        message.complete = true;
        message.awaitingStop = false;
        return next;
      }
      const blockID = d.block_id;
      if (blockID === undefined || !Number.isSafeInteger(blockID) || blockID < 0 || blockID > 4095)
        throw new Error('Invalid block identity');
      if (d.type === 'BLOCK_START') {
        if (!d.kind || !['text', 'thinking', 'tool_use'].includes(d.kind) || message.blocks[blockID]) throw new Error('Invalid block start');
        if (d.signature_delta !== undefined && (d.kind !== 'thinking' || typeof d.signature_delta !== 'string')) throw new Error('Invalid thinking signature');
        if (d.redacted_content !== undefined && (d.kind !== 'thinking' || typeof d.redacted_content !== 'string')) throw new Error('Invalid redacted content');
        if (d.input !== undefined && (d.kind !== 'tool_use' || !d.input || typeof d.input !== 'object' || Array.isArray(d.input))) throw new Error('Invalid initial tool input');
        const block: Block = { ...(d.message_group !== undefined ? { message_group: d.message_group } : {}), type: d.kind, tool_id: d.tool_id, name: d.name, namespace: d.namespace,
          ...(d.kind === 'tool_use' ? { input: d.input ?? {} } : { text: d.text_delta ?? '' }),
          ...(d.thinking_id !== undefined ? { thinking_id: d.thinking_id } : {}),
          ...(d.encrypted_content !== undefined ? { encrypted_content: d.encrypted_content } : {}),
          ...(d.signature_delta !== undefined ? { signature: d.signature_delta } : {}), ...(d.redacted_content !== undefined ? { redacted_content: d.redacted_content } : {}) };
        validateBlock(block);
        // Sparse block indices are not valid canonical message order.
        if (blockID !== message.blocks.length) throw new Error('Block order gap');
        message.blocks.push(block);
        return next;
      }
      const block = message.blocks[blockID];
      if (!block || message.stoppedBlocks.includes(blockID)) throw new Error('Block is not open');
      if (d.type === 'BLOCK_DELTA') {
        if (d.kind && d.kind !== block.type) throw new Error('Block kind changed');
        const updated = { ...block };
        if (d.text_delta !== undefined) {
          if (typeof d.text_delta !== 'string') throw new Error('Invalid text delta');
          if (block.type !== 'text' && block.type !== 'thinking') throw new Error('Text in non-text block');
          updated.text = (block.text || '') + d.text_delta;
        }
        for (const key of ['thinking_id', 'encrypted_content'] as const) {
          if (d[key] !== undefined) {
            if (block[key] !== undefined && block[key] !== d[key]) throw new Error('Opaque thinking metadata changed');
            updated[key] = d[key];
          }
        }
        if (d.signature_delta !== undefined) {
          if (typeof d.signature_delta !== 'string' || block.type !== 'thinking') throw new Error('Invalid thinking signature delta');
          updated.signature = (block.signature || '') + d.signature_delta;
        }
        if (d.tool_args_delta !== undefined) {
          if (typeof d.tool_args_delta !== 'string') throw new Error('Invalid argument delta');
          if (block.type !== 'tool_use') throw new Error('Arguments in non-tool block');
          if (d.tool_args_delta && block.input && Object.keys(block.input).length > 0) throw new Error('Arguments after complete initial input');
          message.argumentFragments[blockID] = (message.argumentFragments[blockID] || '') + d.tool_args_delta;
          if (d.tool_args_delta) delete updated.input;
        }
        message.blocks[blockID] = updated;
        return next;
      }
      if (d.type === 'BLOCK_STOP') {
        if (block.type === 'tool_use') message.blocks[blockID] = { ...block,
          input: message.argumentFragments[blockID] ? parseJSON(message.argumentFragments[blockID]) as unknown : block.input ?? {} };
        message.stoppedBlocks.push(blockID);
        return next;
      }
      throw new Error('Unsupported canonical delta');
    }
    case 'execution': {
      const status = event.payload.status;
      if (!['running', 'completed', 'failed', 'cancelled'].includes(status))
        throw new Error('Invalid execution status');
      if (event.payload.verification_proofs !== undefined) {
        const proofs = event.payload.verification_proofs;
        if (status !== 'completed' || !Array.isArray(proofs) || proofs.length < 1 || proofs.length > 8 ||
            proofs.some(proof => !validVerificationProof(proof) || proof.session_id !== envelope.session_id ||
              proof.turn_id !== envelope.turn_id || proof.actor !== envelope.actor))
          throw new Error('Invalid execution verification proofs');
      }
      const previous = state.executions[envelope.turn_id];
      if (previous && previous !== 'running') throw new Error('Execution is already terminal');
      if (!previous && status !== 'running') throw new Error('Execution has not started');
      if (previous === 'running' && status === 'running') throw new Error('Duplicate execution start');
      next.executions = { ...state.executions, [envelope.turn_id]: status };
      next.activeTurns = status === 'running' ? [...state.activeTurns, envelope.turn_id] :
        state.activeTurns.filter(turn => turn !== envelope.turn_id);
      if (event.payload.error) {
        next.errors = [...state.errors, event.payload.error];
        next.errorOrigins = { ...state.errorOrigins, [state.errors.length]: { turn: envelope.turn_id, sequence: envelope.sequence, terminal: status !== 'running' } };
      }
      if (status !== 'running') {
        next.terminalSources = { ...state.terminalSources, [envelope.turn_id]: { sequence: envelope.sequence, actor: envelope.actor, event_id: envelope.event_id, status, error: event.payload.error } };
        const open = state.messages.filter(m => m.turn === envelope.turn_id && !m.complete);
        if (status === 'completed' && open.length) throw new Error('Execution completed with open messages');
        next.messages = state.messages.map(m => m.turn === envelope.turn_id && !m.complete ?
          { ...m, complete: true, awaitingStop: false, cancelled: status === 'cancelled',
            error: status === 'failed' ? (event.payload.error || 'Execution failed') : undefined } : m);
        next.controls = Object.fromEntries(Object.entries(state.controls).map(([id, control]) =>
          [id, control.turn === envelope.turn_id && !control.response ? { ...control, closed: true } : control]));
      }
      return next;
    }
    case 'control_request': {
      if (!event.request_id || !event.control_kind || state.controls[event.request_id])
        throw new Error('Invalid or duplicate control request');
      next.controls = { ...state.controls, [event.request_id]: {
        kind: event.control_kind, request: event.payload, requestedBy: envelope.actor, turn: envelope.turn_id } };
      return next;
    }
    case 'control_response': {
      const request = state.controls[event.request_id];
      if (!request || request.response || request.closed || request.turn !== envelope.turn_id || request.kind !== event.control_kind)
        throw new Error('Control response has no matching pending request');
      next.controls = { ...state.controls, [event.request_id]: { ...request,
        response: event.payload, resolvedBy: envelope.actor } };
      return next;
    }
    default: throw new Error('Unsupported canonical event');
  }
}
/** Apply a contiguous burst of canonical envelopes while coalescing repeated
 * BLOCK_DELTA array/message clones into a single copy-on-write draft. */
export function reduceSessionBatch(state: SessionState, envelopes: readonly Envelope[]): SessionState {
  if (envelopes.length === 0) return state;
  if (envelopes.length === 1) return reduceSession(state, envelopes[0]);
  let current = state;
  let draftState: SessionState | null = null;
  let msgIndex: Map<string, number> | null = null;
  const clonedMsgs = new Set<number>();
  const clonedBlocks = new Map<number, Set<number>>();
  const flushDraft = () => {
    if (!draftState) return;
    current = draftState;
    draftState = null;
    msgIndex = null;
    clonedMsgs.clear();
    clonedBlocks.clear();
  };
  for (const envelope of envelopes) {
    const event = envelope.event;
    if (event.kind === 'delta' && event.payload.type === 'BLOCK_DELTA') {
      const base = draftState ?? current;
      if (envelope.version !== 1 || envelope.session_id !== base.session || !nonempty(envelope.event_id) ||
          !nonempty(envelope.turn_id) || !nonempty(envelope.actor)) throw new Error('Invalid session envelope');
      const nextSeq = sequence(envelope.sequence);
      const prevSeq = sequence(base.sequence);
      if (nextSeq <= prevSeq) continue;
      if (nextSeq !== prevSeq + 1n) throw new Error('Session replay gap');
      const execution = base.executions[envelope.turn_id];
      if (execution && execution !== 'running') throw new Error('Content follows execution completion');
      if (event.message_id === 'user' && base.messages.some(m => m.originalInput))
        throw new Error('Message identity changed');
      if (!nonempty(event.message_id) || !nonempty(event.role)) throw new Error('Delta requires message identity');
      const d = event.payload;
      if (d.refusal !== undefined) throw new Error('Invalid provider refusal metadata');
      if (d.message_group !== undefined) throw new Error('Invalid authored message group');
      for (const key of ['thinking_id', 'encrypted_content'] as const) {
        if (d[key] !== undefined && (typeof d[key] !== 'string' || d.kind !== 'thinking'))
          throw new Error('Invalid opaque thinking metadata');
      }
      if (!msgIndex) {
        msgIndex = new Map<string, number>();
        for (let i = 0; i < base.messages.length; i++) msgIndex.set(base.messages[i].id, i);
      }
      const index = msgIndex.get(event.message_id) ?? -1;
      if (index < 0) throw new Error('Delta precedes message start');
      const previous = base.messages[index];
      if (previous.role !== event.role || previous.turn !== envelope.turn_id)
        throw new Error('Delta changed message identity');
      if (previous.complete) throw new Error('Delta follows message completion');
      const blockID = d.block_id;
      if (blockID === undefined || !Number.isSafeInteger(blockID) || blockID < 0 || blockID > 4095)
        throw new Error('Invalid block identity');
      const prevBlock = previous.blocks[blockID];
      if (!prevBlock || previous.stoppedBlocks.includes(blockID)) throw new Error('Block is not open');
      if (d.kind && d.kind !== prevBlock.type) throw new Error('Block kind changed');
      if (d.text_delta !== undefined) {
        if (typeof d.text_delta !== 'string') throw new Error('Invalid text delta');
        if (prevBlock.type !== 'text' && prevBlock.type !== 'thinking') throw new Error('Text in non-text block');
      }
      for (const key of ['thinking_id', 'encrypted_content'] as const) {
        if (d[key] !== undefined && prevBlock[key] !== undefined && prevBlock[key] !== d[key])
          throw new Error('Opaque thinking metadata changed');
      }
      if (d.signature_delta !== undefined && (typeof d.signature_delta !== 'string' || prevBlock.type !== 'thinking'))
        throw new Error('Invalid thinking signature delta');
      if (d.tool_args_delta !== undefined) {
        if (typeof d.tool_args_delta !== 'string') throw new Error('Invalid argument delta');
        if (prevBlock.type !== 'tool_use') throw new Error('Arguments in non-tool block');
        if (d.tool_args_delta && prevBlock.input && Object.keys(prevBlock.input).length > 0)
          throw new Error('Arguments after complete initial input');
      }
      if (!draftState) {
        draftState = { ...current, sequence: envelope.sequence, messages: [...current.messages] };
      } else {
        draftState.sequence = envelope.sequence;
      }
      let message = draftState.messages[index];
      if (!clonedMsgs.has(index)) {
        message = {
          ...message,
          blocks: [...message.blocks],
          argumentFragments: { ...message.argumentFragments },
          stoppedBlocks: [...message.stoppedBlocks],
        };
        draftState.messages[index] = message;
        clonedMsgs.add(index);
      }
      let touched = clonedBlocks.get(index);
      if (!touched) {
        touched = new Set<number>();
        clonedBlocks.set(index, touched);
      }
      let updated = message.blocks[blockID];
      if (!touched.has(blockID)) {
        updated = { ...updated };
        message.blocks[blockID] = updated;
        touched.add(blockID);
      }
      if (d.text_delta !== undefined) updated.text = (updated.text || '') + d.text_delta;
      for (const key of ['thinking_id', 'encrypted_content'] as const) {
        if (d[key] !== undefined) updated[key] = d[key];
      }
      if (d.signature_delta !== undefined) updated.signature = (updated.signature || '') + d.signature_delta;
      if (d.tool_args_delta !== undefined) {
        message.argumentFragments[blockID] = (message.argumentFragments[blockID] || '') + d.tool_args_delta;
        if (d.tool_args_delta) delete updated.input;
      }
      continue;
    }
    flushDraft();
    current = reduceSession(current, envelope);
  }
  flushDraft();
  return current;
}
/** UI identity belongs to the projection, never to a canonical tool_id. */
export const toolBlockKey = (message: Pick<ProjectedMessage, 'id'>, index: number): string =>
  JSON.stringify([message.id, index]);
const toolBlocksByArray = new WeakMap<Block[], Array<{ index: number; block: Block }>>();
function extractToolBlocks(blocks: Block[]): Array<{ index: number; block: Block }> {
  let cached = toolBlocksByArray.get(blocks);
  if (cached) return cached;
  cached = [];
  for (let index = 0; index < blocks.length; index++) {
    const block = blocks[index];
    if (block.tool_id && (block.type === 'tool_use' || block.type === 'tool_result')) {
      cached.push({ index, block });
    }
  }
  toolBlocksByArray.set(blocks, cached);
  return cached;
}
export function toolResults(state: SessionState): { byCall: Map<string, Block[]>; matched: Set<string> } {
  type Call = { key: string; turn: string; message: string; resolved: boolean };
  const byCall = new Map<string, Block[]>();
  const matched = new Set<string>();
  const pending = new Map<string, Call[]>();
  const bindings = new Map<string, Call>();
  for (const message of state.messages) for (const { index, block } of extractToolBlocks(message.blocks)) {
    const scope = JSON.stringify([message.turn, block.tool_id]);
    if (block.type === 'tool_use') {
      // A later model response starts a new cycle. Duplicate IDs inside one
      // response stay ambiguous; interleaved execution turns remain separate.
      const previous = (pending.get(block.tool_id!) ?? []).filter(call =>
        call.message === message.id || (!call.resolved && call.turn !== message.turn));
      previous.push({ key: toolBlockKey(message, index), turn: message.turn, message: message.id, resolved: false });
      pending.set(block.tool_id!, previous);
      bindings.delete(scope);
      continue;
    }
    let call = bindings.get(scope);
    if (!call) {
      const candidates = pending.get(block.tool_id!) ?? [];
      const sameTurn = candidates.filter(candidate => candidate.turn === message.turn);
      const eligible = sameTurn.length ? sameTurn : candidates.filter(candidate =>
        !candidate.resolved);
      if (eligible.length !== 1) continue; // Preserve uncorrelated evidence visibly.
      call = eligible[0];
      bindings.set(scope, call);
    }
    call.resolved = true;
    byCall.set(call.key, [...(byCall.get(call.key) ?? []), block]);
    matched.add(toolBlockKey(message, index));
  }
  return { byCall, matched };
}
