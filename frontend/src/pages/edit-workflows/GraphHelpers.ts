export interface BlockDef {
  name: string;
  produces: string;
  accepts: string[];
  custom: boolean;
  requires_input: boolean;
  executor?: string;
  // custom delegate blocks carry these (editable in the block editor):
  consumes?: string;
  persona?: string;
  prompt?: string;
}

// Artifact types a custom block may consume/produce (mirrors ARTIFACT_NAMES).
export const ARTIFACT_TYPES = [
  "none",
  "proposal",
  "plan",
  "branch",
  "frozen_diff",
  "pr",
  "verdict",
  "approval",
  "intent",
];
export interface DefRow {
  name: string;
  valid: boolean;
  version: string;
}
export interface Binding {
  input: string;
  producer: string;
  output: string;
}
export interface GNode {
  id: string;
  block: string;
  custom: boolean;
  produces: string;
  in: Binding[];
  next?: string;
  on_pass?: string;
  on_fail?: string;
  params?: Record<string, unknown>;
}
export interface GraphDef {
  name: string;
  start: string;
  nodes: GNode[];
}
export interface DefResponse {
  valid: boolean;
  name: string;
  version: string;
  canonical: string;
  def: GraphDef;
  error?: string;
}
/* ---- personas + delegates (the per-step assignment options) ---- */

export interface PersonaInfo {
  name: string;
  description?: string;
  builtin?: boolean;
}
// A registered/known model (GET /api/models). Used only to populate the
// delegate picker's suggestions; the field also accepts free text.
export interface ModelInfo {
  name: string;
}

// One step participant: a persona run on a delegate. A gate.roundtable step has
// several (e.g. 4 lenses); a single-action step (implement/author/…) has one.
export interface Participant {
  persona: string;
  delegate: string;
}

export const ROUNDTABLE_BLOCK = "gate.roundtable";
export const IMPLEMENT_BLOCK = "implement";
// foreach.workflow fans each packet out to a CHILD workflow (params.workflow) —
// on the canvas it renders as a callout to that workflow, not a normal block.
export const FOREACH_BLOCK = "foreach.workflow";

// The child workflow a foreach.workflow node calls out to ("" when unset).
export function childWorkflowName(node: GNode): string {
  const w = (node.params as Record<string, unknown> | undefined)?.workflow;
  return typeof w === "string" ? w : "";
}

// Read an implement node's TDD test-author participant (test_persona/test_delegate).
export function readTddTest(node: GNode): Participant {
  const p = (node.params || {}) as Record<string, unknown>;
  return {
    persona: typeof p.test_persona === "string" ? p.test_persona : "",
    delegate: typeof p.test_delegate === "string" ? p.test_delegate : "",
  };
}

// Read the participants a node currently declares, from whichever param shape it
// uses: a roundtable's panel (required = personas, pins = positive agent pins) or a
// single-action step's persona/delegate. Returns [] when none are set.
export function readParticipants(node: GNode): Participant[] {
  const p = (node.params || {}) as Record<string, unknown>;
  const panel = (p.panel || {}) as Record<string, unknown>;
  const strs = (v: unknown): string[] =>
    Array.isArray(v) ? v.filter((x): x is string => typeof x === "string") : [];
  if (Array.isArray(panel.required) || Array.isArray(panel.personas)) {
    const pins = (panel.pins || {}) as Record<string, unknown>;
    // Legacy panels stored delegates in required and lenses in personas. Read
    // that shape until the next edit migrates it to required=lenses + pins.
    const legacy = Array.isArray(panel.personas) && !panel.pins;
    const pers = legacy ? strs(panel.personas) : strs(panel.required);
    const dels = legacy
      ? strs(panel.required)
      : pers.map((persona) =>
          typeof pins[persona] === "string" ? String(pins[persona]) : "",
        );
    const n = Math.max(dels.length, pers.length);
    const out: Participant[] = [];
    for (let i = 0; i < n; i++)
      out.push({ persona: pers[i] || "", delegate: dels[i] || "" });
    return out;
  }
  const persona = typeof p.persona === "string" ? p.persona : "";
  const delegate = typeof p.delegate === "string" ? p.delegate : "";
  if (persona || delegate) return [{ persona, delegate }];
  return [];
}

// The human label for a step: its title param if set, else the node id.
export function nodeTitle(node: GNode): string {
  const t = (node.params as Record<string, unknown> | undefined)?.title;
  return typeof t === "string" && t.trim() ? t : node.id;
}

// A compact "persona@delegate, …" line for the node card, or "" when unset.
// implement nodes in TDD mode also list the test author and a "TDD" marker.
export function participantSummary(node: GNode): string {
  const ps = readParticipants(node).filter((p) => p.persona || p.delegate);
  const tddOn =
    node.block === IMPLEMENT_BLOCK &&
    ((node.params as Record<string, unknown> | undefined)?.tdd === true ||
      (node.params as Record<string, unknown> | undefined)?.tdd === "true");
  if (tddOn) {
    const test = readTddTest(node);
    if (test.persona || test.delegate) ps.push(test);
  }
  if (!ps.length) return tddOn ? "TDD" : "";
  const parts = ps
    .slice(0, 2)
    .map((p) =>
      p.persona && p.delegate
        ? `${p.persona}@${p.delegate}`
        : p.persona || p.delegate,
    );
  const summary =
    parts.join(", ") + (ps.length > 2 ? ` +${ps.length - 2}` : "");
  return tddOn ? `${summary} · TDD` : summary;
}

/* ---- block-style YAML emitter (aimee's yaml.c is block-style only: no flow
 *      sequences). The server canonicalizes + validates on save, so this only
 *      needs to round-trip through wfe_def_parse, not match canonical form. ---- */

// YAML 1.1 reserved words that a bare scalar would be misread as (aimee's yaml.c
// resolves true/false specially; quote anything that could collide).
export const YAML_RESERVED = new Set([
  "true",
  "false",
  "null",
  "yes",
  "no",
  "on",
  "off",
  "y",
  "n",
  "~",
]);
export function isBareSafe(s: string): boolean {
  return (
    /^[A-Za-z0-9_./]+$/.test(s) && // no leading '-' (would read as a sequence/scalar)
    !/^-?\d/.test(s) && // not a number
    !YAML_RESERVED.has(s.toLowerCase())
  );
}
export function scalar(v: unknown): string {
  if (typeof v === "boolean") return v ? "true" : "false";
  if (typeof v === "number") return String(v);
  const s = String(v);
  return isBareSafe(s) ? s : JSON.stringify(s);
}
export function emitYamlValue(v: unknown, indent: number, out: string[]): void {
  const pad = " ".repeat(indent);
  if (Array.isArray(v)) {
    for (const item of v) {
      if (item !== null && typeof item === "object") {
        out.push(`${pad}-`);
        emitYamlValue(item, indent + 2, out);
      } else {
        out.push(`${pad}- ${scalar(item)}`);
      }
    }
  } else if (v !== null && typeof v === "object") {
    // quote keys too: params are user-edited JSON, so a key with ':'/'#'/a
    // reserved word must not be emitted bare (would restructure the parse).
    for (const [k, val] of Object.entries(v as Record<string, unknown>)) {
      if (val !== null && typeof val === "object") {
        out.push(`${pad}${scalar(k)}:`);
        emitYamlValue(val, indent + 2, out);
      } else {
        out.push(`${pad}${scalar(k)}: ${scalar(val)}`);
      }
    }
  }
}

export function emitWorkflowYaml(g: GraphDef): string {
  const out: string[] = [];
  out.push(`name: ${scalar(g.name)}`);
  if (g.start) out.push(`start: ${scalar(g.start)}`);
  out.push("nodes:");
  for (const n of g.nodes) {
    out.push(`  - id: ${scalar(n.id)}`);
    out.push(`    block: ${scalar(n.block)}`);
    if (n.in.length) {
      out.push("    in:");
      // `in` is a MAP (input_name -> "producer.output"); quote each field so an
      // id/name with YAML-special chars can't break or restructure the parse.
      for (const b of n.in)
        out.push(
          `      ${scalar(b.input)}: ${scalar(`${b.producer}.${b.output || "out"}`)}`,
        );
    }
    if (n.params && Object.keys(n.params).length) {
      out.push("    params:");
      emitYamlValue(n.params, 6, out);
    }
    if (n.next) out.push(`    next: ${scalar(n.next)}`);
    if (n.on_pass) out.push(`    on_pass: ${scalar(n.on_pass)}`);
    if (n.on_fail) out.push(`    on_fail: ${scalar(n.on_fail)}`);
  }
  return out.join("\n") + "\n";
}

/* ---- layered auto-layout (the def carries no coordinates) ---- */

export function autoLayout(g: GraphDef): Record<string, { x: number; y: number }> {
  const depth: Record<string, number> = {};
  const adj = (n: GNode): string[] =>
    [n.next, n.on_pass, n.on_fail].filter((x): x is string => !!x);
  const start = g.start || (g.nodes[0]?.id ?? "");
  const queue: string[] = start ? [start] : [];
  depth[start] = 0;
  while (queue.length) {
    const cur = queue.shift() as string;
    const node = g.nodes.find((n) => n.id === cur);
    if (!node) continue;
    for (const t of adj(node)) {
      if (!(t in depth)) {
        depth[t] = depth[cur] + 1;
        queue.push(t);
      }
    }
  }
  let maxd = 0;
  for (const n of g.nodes) {
    if (!(n.id in depth)) depth[n.id] = 0;
    maxd = Math.max(maxd, depth[n.id]);
  }
  const rowOf: Record<number, number> = {};
  const pos: Record<string, { x: number; y: number }> = {};
  for (const n of g.nodes) {
    const d = depth[n.id];
    const row = rowOf[d] || 0;
    rowOf[d] = row + 1;
    pos[n.id] = { x: 40 + d * 230, y: 30 + row * 120 };
  }
  return pos;
}

export const NODE_W = 160;
export const NODE_H = 56;

