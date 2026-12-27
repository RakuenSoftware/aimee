import { memo } from "react";
import { Panel, Badge, EmptyState, KeyValue, Button } from "@rakuensoftware/smoothgui";
import { fmtCompact } from "../../shared/format";
import type { ModelCfg, ModelStats, ProbeState } from "./modelTypes";

function StaticChips({ label, values, emptyHint }: { label: string; values: string[]; emptyHint?: string }) {
  return (
    <div style={{ margin: "6px 0" }}>
      <span style={{ color: "var(--sg-text-faint)", fontSize: 12 }}>{label}</span>
      <div style={{ display: "flex", flexWrap: "wrap", gap: 4, marginTop: 3 }}>
        {values.length === 0 ? (
          <span style={{ color: "var(--sg-text-pale)", fontSize: 11 }}>{emptyHint || "—"}</span>
        ) : (
          values.map((r) => (
            <span
              key={r}
              style={{
                fontSize: 12,
                padding: "1px 7px",
                borderRadius: 4,
                border: "1px solid var(--sg-border-medium)",
                background: "var(--sg-surface-alt)",
                color: "var(--sg-text-muted)",
              }}
            >
              {r}
            </span>
          ))
        )}
      </div>
    </div>
  );
}

/* One model: READ-ONLY overview (config + availability + stats). All mutations
   live in ModelEditModal, so no binding can change from this list. */
export const ModelCard = memo(function ModelCard({
  cfg,
  stats,
  probe,
  onProbe,
  onEdit,
}: {
  cfg: ModelCfg;
  stats?: ModelStats;
  probe?: ProbeState;
  onProbe: (name: string) => void;
  onEdit: (cfg: ModelCfg) => void;
}) {
  const pstate = probe?.status || "idle";
  const dot =
    pstate === "ok"
      ? { c: "var(--sg-success-dark)", t: "available" }
      : pstate === "down"
        ? { c: "var(--sg-danger)", t: "unavailable" }
        : pstate === "probing"
          ? { c: "var(--sg-warning)", t: "probing…" }
          : { c: "var(--sg-text-pale)", t: pstate === "not-tested" ? "not tested" : "unknown" };

  const successPct =
    stats && stats.total_calls > 0
      ? `${Math.round(stats.success_rate * 100)}%`
      : "—";

  return (
    <Panel title={cfg.name}>
      <div style={{ display: "flex", gap: 16, flexWrap: "wrap", alignItems: "flex-start" }}>
        {/* left: configuration (read-only) */}
        <div style={{ flex: "1 1 260px", minWidth: 240 }}>
          <div style={{ display: "flex", alignItems: "center", gap: 6, margin: "2px 0 4px" }}>
            <Badge
              label={cfg.enabled ? "enabled" : "disabled"}
              variant={cfg.enabled ? "success" : "neutral"}
            />
          </div>
          <KeyValue label="provider" value={cfg.registration || cfg.provider || "—"} />
          <KeyValue label="context window" value={cfg.effective_context_window ? `${cfg.effective_context_window.toLocaleString()} (${cfg.context_window_source || "resolved"})` : "unknown"} />
          <KeyValue label="max output" value={cfg.effective_max_output ? `${cfg.effective_max_output.toLocaleString()} (${cfg.max_output_source || "resolved"})` : "unknown"} />
          <KeyValue label="input / output / cached price" value={[
            [cfg.price_in_per_mtok, cfg.price_in_declared], [cfg.price_out_per_mtok, cfg.price_out_declared], [cfg.price_cached_per_mtok, cfg.price_cached_declared],
          ].map(([v, declared]) => declared ? `$${v || 0}/Mtok (declared)` : typeof v === "number" && v > 0 ? `$${v}/Mtok (resolved)` : "unknown").join(" / ")} />
          <KeyValue label="model" value={cfg.model || "—"} />
          <KeyValue label="endpoint" value={cfg.endpoint || "(cli / none)"} mono />
          {typeof cfg.cost_tier === "number" && (
            <KeyValue label="cost tier" value={String(cfg.cost_tier)} />
          )}
          {typeof cfg.max_parallel === "number" && cfg.max_parallel > 0 && (
            <KeyValue label="max parallel" value={String(cfg.max_parallel)} />
          )}
          {typeof cfg.max_turns === "number" && cfg.max_turns >= 0 && (
            <KeyValue label="max turns" value={String(cfg.max_turns)} />
          )}
          <KeyValue label="tools" value={cfg.tools_enabled ? "enabled" : "disabled"} />
          {cfg.reasoning_effort && (
            <KeyValue label="effort" value={cfg.reasoning_effort} />
          )}
          <StaticChips label="roles" values={cfg.roles || []} />
          <StaticChips label="personas" values={cfg.personas || []} emptyHint="(none = all)" />
        </div>

        {/* middle: availability */}
        <div style={{ flex: "0 0 180px" }}>
          <div style={{ display: "flex", alignItems: "center", gap: 6 }}>
            <span
              style={{
                width: 9,
                height: 9,
                borderRadius: "50%",
                background: dot.c,
                display: "inline-block",
              }}
            />
            <span style={{ fontSize: 13, color: "var(--sg-text-muted)" }}>{dot.t}</span>
          </div>
          {probe?.latency_ms != null && pstate === "ok" && (
            <div style={{ fontSize: 12, color: "var(--sg-text-faint)", marginTop: 2 }}>
              {probe.latency_ms} ms
            </div>
          )}
          {probe?.msg && (pstate === "down" || pstate === "not-tested") && (
            <div
              style={{ fontSize: 11, color: pstate === "down" ? "var(--sg-danger)" : "var(--sg-text-faint)", marginTop: 2, wordBreak: "break-word" }}
              title={probe.msg}
            >
              {probe.msg.slice(0, 80)}
            </div>
          )}
          <Button
            size="sm"
            onClick={() => onProbe(cfg.name)}
            style={{ marginTop: 6 }}
            disabled={pstate === "probing"}
            title="Test whether this model is reachable right now."
          >
            {pstate === "probing" ? "probing…" : "Probe"}
          </Button>
        </div>

        {/* right: run stats */}
        <div style={{ flex: "1 1 220px", minWidth: 200 }}>
          <div style={{ fontSize: 12, color: "var(--sg-text-hint)", marginBottom: 2 }}>run stats</div>
          {stats && stats.total_calls > 0 ? (
            <>
              <KeyValue label="runs" value={String(stats.total_calls)} />
              <KeyValue
                label="ok / failed"
                value={`${stats.successful_calls} / ${stats.failed_calls}`}
              />
              <KeyValue label="success" value={successPct} />
              <KeyValue label="avg latency" value={`${stats.avg_latency_ms} ms`} />
              <KeyValue
                label="tokens (in/out)"
                value={`${fmtCompact(stats.prompt_tokens)} / ${fmtCompact(stats.completion_tokens)}`}
              />
              {stats.estimated_cost_usd > 0 && (
                <KeyValue label="est. cost" value={`$${stats.estimated_cost_usd.toFixed(4)}`} />
              )}
            </>
          ) : (
            <EmptyState message="no runs recorded yet" inline />
          )}
        </div>
      </div>

      <div style={{ marginTop: 8, borderTop: "1px solid var(--sg-border-light)", paddingTop: 8 }}>
        <Button
          variant="primary"
          size="sm"
          onClick={() => onEdit(cfg)}
          title="Open the editor to change this model's config and role/persona bindings."
        >
          Edit
        </Button>
      </div>
    </Panel>
  );
});
