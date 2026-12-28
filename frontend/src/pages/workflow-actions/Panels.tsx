import { memo, useEffect, useState } from "react";
import { Badge, EmptyState } from "@rakuensoftware/smoothgui";
import { usePendingKeys } from "../../hooks/usePendingKeys";
import {
  KIND_LABEL,
  loadWorkflowConfig,
  prHref,
  saveWorkflowConfig,
  type Item,
  type WfEvent,
} from "./types";

export { TriggersPanel, triggerRulesPayload, triggerValidationError } from "./TriggersPanel";
export { Composer } from "./ComposerPanel";

const RUN_POLICY_FIELDS: { key: string; label: string; help: string; kind: "int" | "bool"; min?: number; max?: number }[] = [
  {
    key: "trigger.max_concurrent",
    label: "Trigger admission cap",
    kind: "int",
    help: "Maximum active runs admitted across configured triggers. New proposals remain queued for a later scheduler pass when the cap is reached. Default 2. 0 pauses new admission.",
  },
  {
    key: "trigger.scan_interval_secs",
    label: "Proposal scan interval",
    kind: "int",
    help: "Seconds between live scans of configured pending-proposal directories. Default 5.",
  },
  {
    key: "autonomy.auto_resume_cap_parks",
    label: "Auto-resume wall-cap parks",
    kind: "bool",
    help: "When on (default), a run that hits its per-resume wall-clock window is resumed so it keeps going instead of being abandoned. Bounded by max auto-resumes.",
  },
  {
    key: "autonomy.max_wall_secs",
    label: "Max wall seconds / resume",
    kind: "int",
    help: "Per-resume wall-clock cap in seconds. On breach the run parks and (if auto-resume is on) is given a fresh window. Default 1800.",
  },
  {
    key: "autonomy.max_turns",
    label: "Max turns / run",
    kind: "int",
    help: "Cumulative per-run turn cap — the ultimate runaway backstop (auto-resume does not reset it). Default 300.",
  },
  {
    key: "autonomy.max_resumes",
    label: "Max auto-resumes / run",
    kind: "int",
    help: "How many times a run may auto-resume before the reaper is allowed to abandon it. Default 50. 0 = never auto-resume.",
  },
  {
    key: "autonomy.stale_abandon_secs",
    label: "Stale-abandon grace (s)",
    kind: "int",
    help: "Grace before a stuck/capped park is reaped -> abandoned. Default 3600. 0 disables the reaper.",
  },
  {
    key: "autonomy.concurrency",
    label: "Concurrency",
    kind: "int",
    help: "Max autonomous runs driven concurrently per scheduler sweep. Default 5.",
  },
  {
    key: "autonomy.delegate_pending_secs",
    label: "Unassigned delegate lease (s)",
    kind: "int",
    min: 2,
    max: 3600,
    help: "Seconds an admitted delegate job may remain pending without an assigned eligible agent before it is cancelled and safely retried. Live range 2–3600; default 120.",
  },
];

// Collapsible run-policy editor: loads the autonomy.* config on first open and writes
// each change back via the same /api/config/set the Settings page uses.
export function RunPolicyPanel({ editable }: { editable: boolean }) {
  const [open, setOpen] = useState(false);
  const [cfg, setCfg] = useState<Record<string, unknown> | null>(null);
  const saving = usePendingKeys();
  const [err, setErr] = useState<string | null>(null);
  useEffect(() => {
    if (!open || cfg !== null) return;
    let cancelled = false;
    setErr(null);
    loadWorkflowConfig()
      .then((value) => {
        if (!cancelled) setCfg(value);
      })
      .catch((error: Error) => {
        if (!cancelled) setErr(`Could not load run policy: ${error.message}`);
      });
    return () => {
      cancelled = true;
    };
  }, [open, cfg]);
  const save = async (key: string, value: unknown) => {
    await saving.run(key, async () => {
      setErr(null);
      try {
        const r = await saveWorkflowConfig(key, value);
        if (r.ok) setCfg((c) => ({ ...(c || {}), [key]: r.value }));
        else setErr(`${key}: ${r.error}`);
      } catch (error) {
        setErr(`${key}: ${error instanceof Error ? error.message : "save failed"}`);
      }
    });
  };
  return (
    <div style={{ marginTop: 10, borderTop: "1px solid var(--sg-border-light)", paddingTop: 8 }}>
      <div
        onClick={() => setOpen((v) => !v)}
        style={{ display: "flex", alignItems: "center", gap: 6, cursor: "pointer", userSelect: "none" }}
      >
        <span style={{ fontSize: 11, color: "var(--sg-text-hint)", width: 10 }}>{open ? "▾" : "▸"}</span>
        <span style={{ fontWeight: 600, fontSize: 13 }}>⚙ Run policy</span>
        <span style={{ marginLeft: "auto", fontSize: 11, color: "var(--sg-text-pale)" }}>admission + autonomy caps</span>
      </div>
      {open && (
        <div style={{ marginTop: 6 }}>
          {cfg === null && !err ? (
            <div style={{ fontSize: 12, color: "var(--sg-text-hint)" }}>Loading…</div>
          ) : cfg === null ? (
            <div style={{ fontSize: 11, color: "var(--sg-danger-dark)" }}>{err}</div>
          ) : (
            <>
              <div style={{ fontSize: 11, color: "var(--sg-text-hint)", lineHeight: 1.4, marginBottom: 6 }}>
                {editable
                  ? "Admission, safety caps, and auto-resume for autonomous runs. Changes apply live."
                  : "Read-only. Administrator access is required to change global run policy."}
              </div>
              {RUN_POLICY_FIELDS.map((f) => (
                <div
                  key={f.key}
                  title={f.help}
                  style={{ display: "flex", alignItems: "center", gap: 8, padding: "3px 0" }}
                >
                  <span style={{ fontSize: 12, width: 190 }}>{f.label}</span>
                  {f.kind === "bool" ? (
                    <input
                      type="checkbox"
                      checked={!!cfg?.[f.key]}
                      disabled={!editable || saving.isPending(f.key)}
                      onChange={(e) => save(f.key, e.target.checked)}
                    />
                  ) : (
                    <input
                      type="number"
                      min={f.min}
                      max={f.max}
                      defaultValue={Number(cfg?.[f.key] ?? 0)}
                      disabled={!editable || saving.isPending(f.key)}
                      style={{
                        width: 90,
                        fontFamily: "ui-monospace, monospace",
                        fontSize: 12,
                        padding: "2px 4px",
                      }}
                      onBlur={(e) => {
                        const v = parseInt(e.target.value, 10);
                        const inRange =
                          !Number.isNaN(v) &&
                          (f.min === undefined || v >= f.min) &&
                          (f.max === undefined || v <= f.max);
                        if (!inRange) {
                          setErr(`${f.label} must be between ${f.min ?? 0} and ${f.max ?? "the supported maximum"}.`);
                          e.currentTarget.value = String(cfg?.[f.key] ?? 0);
                          return;
                        }
                        if (v !== Number(cfg?.[f.key])) save(f.key, v);
                      }}
                    />
                  )}
                  {saving.isPending(f.key) && <span style={{ fontSize: 11, color: "var(--sg-text-hint)" }}>saving…</span>}
                </div>
              ))}
              {err && <div style={{ fontSize: 11, color: "var(--sg-danger-dark)", marginTop: 4 }}>{err}</div>}
            </>
          )}
        </div>
      )}
    </div>
  );
}



export const StatusHeader = memo(function StatusHeader({ item }: { item: Item }) {
  const pr = item.pr_ref ? prHref(item.pr_ref) : null;
  return (
    <div
      style={{
        display: "grid",
        gridTemplateColumns: "repeat(auto-fill, minmax(180px, 1fr))",
        gap: "2px 16px",
        fontSize: 13,
        margin: "6px 0 10px",
      }}
    >
      <Field k="stage" v={item.stage} />
      <Field k="workflow" v={`${item.workflow} · v${(item.version || "").slice(0, 8)}`} />
      {item.repo ? <Field k="repo" v={item.repo} /> : null}
      {typeof item.cum_cost_usd === "number" && (
        <Field
          k="cost"
          v={
            item.work_item_max_cost_usd
              ? `$${item.cum_cost_usd.toFixed(4)} / $${item.work_item_max_cost_usd.toFixed(2)}`
              : `$${item.cum_cost_usd.toFixed(4)}`
          }
        />
      )}
      {item.pr_ref ? (
        <div style={{ display: "flex", gap: 8 }}>
          <span style={{ color: "var(--sg-text-faint)" }}>PR</span>
          {pr ? (
            <a href={pr} target="_blank" rel="noreferrer" style={{ color: "var(--sg-info)" }}>
              {item.pr_ref}
            </a>
          ) : (
            <span style={{ fontFamily: "monospace" }}>{item.pr_ref}</span>
          )}
        </div>
      ) : null}
      {item.override_count ? <Field k="overrides" v={String(item.override_count)} /> : null}
      {item.submitter ? <Field k="submitter" v={item.submitter} /> : null}
    </div>
  );
});

export const Timeline = memo(function Timeline({ events }: { events: WfEvent[] }) {
  if (!events.length) return <EmptyState message="No events yet." inline />;
  return (
    <div style={{ display: "flex", flexDirection: "column", gap: 0 }}>
      {events.map((e) => (
        <div
          key={e.id}
          style={{
            display: "flex",
            gap: 10,
            padding: "6px 0",
            borderBottom: "1px solid var(--sg-surface-alt)",
            fontSize: 13,
          }}
        >
          <span style={{ color: "var(--sg-text-pale)", fontSize: 11, width: 130, flexShrink: 0 }}>
            {e.created_at}
          </span>
          <span style={{ flexShrink: 0, width: 120 }}>
            <Badge label={KIND_LABEL[e.kind] || e.kind} variant="neutral" />
          </span>
          <span style={{ flex: 1, minWidth: 0 }}>
            <span style={{ color: "var(--sg-text-muted)" }}>{e.stage}</span>
            {e.detail ? <span style={{ color: "var(--sg-text-faint)" }}> — {e.detail}</span> : null}
            <span style={{ color: "var(--sg-text-pale)", fontSize: 11 }}>
              {" "}
              ({e.actor}
              {e.cost_usd ? `, $${e.cost_usd.toFixed(4)}` : ""})
            </span>
          </span>
        </div>
      ))}
    </div>
  );
});

function Field({ k, v }: { k: string; v: string }) {
  return (
    <div style={{ display: "flex", gap: 8 }}>
      <span style={{ color: "var(--sg-text-faint)" }}>{k}</span>
      <span style={{ overflowWrap: "anywhere" }}>{v}</span>
    </div>
  );
}
