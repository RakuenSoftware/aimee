import type { CSSProperties } from "react";
import type { BadgeVariant } from "@rakuensoftware/smoothgui";

export interface Item {
  id: string;
  workflow: string;
  version: string;
  stage: string;
  state: string; // active | accepted | rejected | stopped | abandoned
  mode: string;
  pause_reason: string;
  repo: string;
  proposal_name?: string;
  pr_ref?: string;
  submitter?: string;
  cum_cost_usd?: number;
  work_item_max_cost_usd?: number;
  override_count?: number;
}
export interface WfEvent {
  id: number;
  stage: string;
  kind: string;
  actor: string;
  detail: string;
  cost_usd: number;
  created_at: string;
}
// A configured trigger rule (aimee.yaml `trigger_rules`) that auto-starts runs.
export interface Trigger {
  source: string;
  event: string;
  schedule: string;
  mode: string;
  template: string;
  workspace: string;
  max_spend_usd?: number;
  origin?: "config" | "workflow";
  last_error?: string;
}

export interface TriggerRegistryResponse {
  triggers: Trigger[];
  version: string;
  operator?: boolean;
  editable?: boolean;
  max_rules?: number;
  registry_error?: string;
}

export interface WorkspaceOption {
  label: string;
  value: string;
}

export const POLL_MS = 4000;
export const DRAFT_KEY = "aimee_proposal_draft"; // cleared on logout (App.tsx)
export const SCAFFOLD = `## Goal

## Motivation

## Approach

## Risks

## Tests
`;

export interface Draft {
  title: string;
  body: string;
  workflow: string;
  repo: string;
}

export function proposalDraftError(draft: Draft): string {
  if (!draft.body.trim()) return "Proposal body is empty.";
  if (!draft.repo.trim()) return "Choose a repository checkout before starting the workflow.";
  return "";
}
export const emptyDraft = (): Draft => ({ title: "", body: SCAFFOLD, workflow: "build", repo: "" });
export function loadDraft(): Draft {
  try {
    const raw = localStorage.getItem(DRAFT_KEY);
    if (raw) return { ...emptyDraft(), ...(JSON.parse(raw) as Partial<Draft>) };
  } catch {
    /* corrupt/absent draft → start fresh */
  }
  return emptyDraft();
}

export async function getJSON<T>(url: string): Promise<T> {
  const r = await fetch(url, { headers: { "X-CSRF-Token": window._csrf || "" } });
  let data: unknown = {};
  try { data = await r.json(); } catch { /* the status still carries the failure */ }
  if (!r.ok) {
    const message = data && typeof data === "object" && "error" in data
      ? String((data as { error?: unknown }).error || `HTTP ${r.status}`)
      : `HTTP ${r.status}`;
    throw new Error(message);
  }
  return data as T;
}
export async function postJSON<T>(url: string, body: unknown): Promise<{ status: number; data: T }> {
  const r = await fetch(url, {
    method: "POST",
    headers: { "Content-Type": "application/json", "X-CSRF-Token": window._csrf || "" },
    body: JSON.stringify(body),
  });
  let data = {} as T;
  try {
    data = (await r.json()) as T;
  } catch {
    /* empty body ok */
  }
  return { status: r.status, data };
}

export async function loadWorkflowConfig(): Promise<Record<string, unknown>> {
  return (await getJSON<{ config: Record<string, unknown> }>("/api/workflow/config")).config || {};
}

export async function saveWorkflowConfig(key: string, value: unknown, previousVersion?: string): Promise<{ ok: boolean; status: number; value?: unknown; error?: string }> {
  const response = await postJSON<{ ok?: boolean; key?: string; value?: unknown; error?: string }>("/api/workflow/config/set", { key, value, ...(previousVersion ? { previous_version: previousVersion } : {}) });
  return response.status >= 200 && response.status < 300 && response.data.ok === true && response.data.key === key && !response.data.error
    ? { ok: true, status: response.status, value: response.data.value ?? value }
    : { ok: false, status: response.status, error: response.data.error || `save failed (${response.status})` };
}

// A bare method call (POST/DELETE) with no body — used for the lifecycle actions.
// Returns the status + parsed body (best effort) like postJSON.
export async function sendAction<T>(url: string, method: "POST" | "DELETE"): Promise<{ status: number; data: T }> {
  const r = await fetch(url, {
    method,
    headers: { "X-CSRF-Token": window._csrf || "" },
  });
  let data = {} as T;
  try {
    data = (await r.json()) as T;
  } catch {
    /* empty body ok */
  }
  return { status: r.status, data };
}

export const isTerminal = (s: string) =>
  s === "accepted" || s === "rejected" || s === "stopped" || s === "abandoned";

// The Go WFE API uses human_gate/manual while the retained C workflow surface
// uses pending_human/operator_paused. The runtime UI fronts either engine, so
// control visibility must understand both wire-compatible spellings.
export const isHumanGatePause = (reason: string) => reason === "human_gate" || reason === "pending_human";

// A human status label + tone from the row's state + pause_reason + stage. Derived
// strictly from the documented enums — no invented "drafting" state.
export function statusOf(it: Item): { label: string; variant: BadgeVariant } {
  if (it.state === "accepted") return { label: "merged (accepted)", variant: "success" };
  if (it.state === "rejected") return { label: "rejected", variant: "error" };
  if (it.state === "stopped") return { label: "stopped", variant: "neutral" };
  if (it.state === "abandoned") return { label: "abandoned", variant: "neutral" };
  // active:
  switch (it.pause_reason) {
    case "manual":
    case "operator_paused":
      return { label: `paused · ${it.stage}`, variant: "warning" };
    case "human_gate":
    case "pending_human":
      return { label: `awaiting approval · ${it.stage}`, variant: "warning" };
    case "ci_pending":
      return { label: "CI running", variant: "running" };
    case "merge_pending":
      return { label: "merging", variant: "running" };
    case "panel_degraded":
    case "panel_unreachable":
      return { label: `parked · ${it.pause_reason}`, variant: "warning" };
    case "budget_exceeded":
      return { label: "parked · budget exceeded", variant: "error" };
    case "failed":
      return { label: "parked · failed", variant: "error" };
    case "max_attempts":
      return { label: "parked · max attempts", variant: "error" };
    case "stuck":
      // The engine can't advance this stage (unresolvable stage / no executor);
      // it needs a human to fix + resume or abandon. Never shown as "running".
      return { label: `stuck at ${it.stage}`, variant: "error" };
    default:
      // Any other non-empty pause_reason still means parked — never render a
      // paused item as "running". Only a truly un-paused active item is running.
      if (it.pause_reason) return { label: `parked · ${it.pause_reason}`, variant: "warning" };
      return { label: `running · ${it.stage}`, variant: "running" };
  }
}

// A lifecycle event kind → a compact human verb for the timeline.
export const KIND_LABEL: Record<string, string> = {
  create: "created",
  advance: "advanced",
  loop: "looped back",
  pause: "paused",
  failed: "failed",
  terminal: "completed",
  resume: "resumed",
  approve: "approved",
  reject: "rejected",
  reject_retry: "rejected (retry)",
  override: "overridden",
  rejected: "rejected",
  abandon: "stopped",
};

// pr_ref is opaque (a PR number or a URL). Render a link when it looks like one.
export function prHref(pr: string): string | null {
  if (/^https?:\/\//.test(pr)) return pr;
  return null;
}

export const inp: CSSProperties = {
  fontSize: 13,
  padding: "5px 7px",
  border: "1px solid var(--sg-border-medium)",
  borderRadius: 4,
  width: "100%",
  boxSizing: "border-box",
};

