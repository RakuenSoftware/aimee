import type React from "react";
import { apiGetJsonOrThrow, apiPostJson } from "../../api/client";

// GET /api/models -> one entry per configured model (server_agent_to_json).
export interface ModelCfg {
  name: string;
  endpoint: string;
  model: string;
  auth_type?: string;
  provider: string;
  cost_tier?: number;
  enabled: boolean;
  tools_enabled?: boolean;
  primary_only?: boolean;
  max_turns?: number;
  max_parallel?: number;
  context_window?: number;
  registration?: string;
  max_output?: number;
  effective_context_window?: number;
  effective_max_output?: number;
  context_window_source?: string;
  max_output_source?: string;
  price_in_per_mtok?: number;
  price_out_per_mtok?: number;
  price_cached_per_mtok?: number;
  price_in_declared?: boolean;
  price_out_declared?: boolean;
  price_cached_declared?: boolean;
  roles?: string[];
  personas?: string[];
  reasoning_effort?: string;
}

// GET /api/models/stats -> per-model run stats (agent_log JOIN token_audit).
export interface ModelStats {
  name: string;
  total_calls: number;
  successful_calls: number;
  failed_calls: number;
  success_rate: number; // 0..1
  avg_latency_ms: number;
  prompt_tokens: number;
  completion_tokens: number;
  cache_write_tokens: number;
  cache_read_tokens: number;
  estimated_cost_usd: number;
}

// POST /api/models/probe -> live reachability of one model.
export interface ProbeResult {
  name: string;
  execution_ok?: boolean;
  execution_tested?: boolean;
  model_available?: boolean;
  latency_ms?: number;
  execution_message?: string;
  execution_error?: string;
  model_probe?: string;
  error?: string;
}

export type ProbeState = {
  status: "idle" | "probing" | "ok" | "down" | "not-tested";
  latency_ms?: number;
  msg?: string;
};

export const PROVIDERS = ["openai", "anthropic", "gemini", "mistral"];

export const getJSON = <T,>(url: string): Promise<T> =>
  apiGetJsonOrThrow<T>(url, "Model service unavailable");

export async function postArgs<T extends { error?: string }>(url: string, args: string[]): Promise<T> {
  const { status, data } = await apiPostJson<T>(url, { args });
  if (status < 200 || status >= 300) {
    const msg = (data && typeof data === "object" && typeof data.error === "string" && data.error)
      || `request failed (HTTP ${status})`;
    return { ...(data && typeof data === "object" ? data : {}), error: msg } as T;
  }
  return data;
}

const btn: React.CSSProperties = {
  fontSize: 13,
  padding: "4px 10px",
  border: "1px solid var(--sg-border-medium)",
  borderRadius: 4,
  background: "var(--sg-surface)",
  cursor: "pointer",
};

export const btnSmall: React.CSSProperties = { ...btn, padding: "2px 8px", fontSize: 12 };

export const inp: React.CSSProperties = {
  fontSize: 13,
  padding: "4px 6px",
  border: "1px solid var(--sg-border-medium)",
  borderRadius: 4,
  width: "100%",
  boxSizing: "border-box",
};
