import { useState } from "react";
import { Badge, Button } from "@rakuensoftware/smoothgui";
import {
  getJSON,
  inp,
  saveWorkflowConfig,
  type Trigger,
  type TriggerRegistryResponse,
  type WorkspaceOption,
} from "./types";

export function triggerValidationError(trigger: Trigger): string {
  const workspace = trigger.workspace.trim();
  if (!workspace) return "Choose a repository or enter its server-visible checkout path.";
  if (!workspace.startsWith("/") || /[\u0000-\u001f\u007f]/.test(workspace)) {
    return "Enter an absolute server-visible checkout path (for example /srv/repos/project).";
  }
  if (!trigger.template.trim()) return "Choose a saved workflow.";
  const directory = trigger.event.trim();
  if (!directory) return "Enter the repository-relative directory to watch.";
  if (directory.includes("\\") || /[\u0000-\u001f\u007f]/.test(directory)) {
    return "Use a repository path with forward slashes and no control characters.";
  }
  const parts = directory.split("/");
  if (directory.startsWith("/") || parts.includes("..") || directory === ".") {
    return "The watched directory must stay inside the repository (for example docs/proposals/pending).";
  }
  if (trigger.schedule.trim().startsWith("-")) return "A branch or ref cannot start with '-'.";
  if (trigger.mode !== "autonomous" && trigger.mode !== "interactive") return "Choose a supported run mode.";
  if (trigger.max_spend_usd !== undefined && (!Number.isFinite(trigger.max_spend_usd) || trigger.max_spend_usd < 0)) {
    return "The spend cap must be zero or a positive dollar amount.";
  }
  return "";
}

export function triggerRulesPayload(triggers: Trigger[]) {
  return triggers.filter((t) => t.origin !== "workflow").map((t) => ({
    source: "watch-dir",
    event: t.event.trim() || "docs/proposals/pending",
    schedule: t.schedule.trim(),
    mode: t.mode || "autonomous",
    pipeline: {
      template: t.template.trim(),
      workspace: t.workspace.trim(),
      ...(t.max_spend_usd && t.max_spend_usd > 0 ? { max_spend_usd: t.max_spend_usd } : {}),
    },
  }));
}

function emptyTrigger(workflows: string[], workspaces: WorkspaceOption[]): Trigger {
  return {
    source: "watch-dir",
    event: "docs/proposals/pending",
    schedule: "",
    mode: "autonomous",
    template: workflows[0] || "build",
    workspace: workspaces.length === 1 ? workspaces[0].value : "",
    origin: "config",
  };
}

// The configured trigger rules that auto-start runs, rendered as a compact,
// collapsible section above the run list. Config-origin rules are edited through
// a guarded form; graph-native triggers remain read-only and point back to the
// workflow editor that owns them.
export function TriggersPanel({
  triggers,
  onChange,
  version,
  onVersion,
  workflows,
  workspaces,
  editable,
  maxRules,
  registryError,
  loadError,
  open,
  onToggle,
}: {
  triggers: Trigger[];
  onChange: (triggers: Trigger[]) => void;
  version: string;
  onVersion: (version: string) => void;
  workflows: string[];
  workspaces: WorkspaceOption[];
  editable: boolean;
  maxRules: number;
  registryError: string;
  loadError: string;
  open: boolean;
  onToggle: () => void;
}) {
  const [saving, setSaving] = useState(false);
  const [error, setError] = useState("");
  const [notice, setNotice] = useState("");
  const [editing, setEditing] = useState<number | "new" | null>(null);
  const [draft, setDraft] = useState<Trigger>(() => emptyTrigger(workflows, workspaces));

  const reload = async () => {
    const current = await getJSON<TriggerRegistryResponse>("/api/workflow/triggers");
    onChange(current.triggers || []);
    onVersion(current.version || "");
  };
  const persist = async (next: Trigger[]): Promise<boolean> => {
    setSaving(true);
    setError("");
    setNotice("");
    try {
      const result = await saveWorkflowConfig("trigger_rules", triggerRulesPayload(next), version);
      if (!result.ok) {
        if (result.status === 409) {
          try { await reload(); } catch { /* retain the conflict error */ }
          setError("Triggers changed in another session. The current registry was reloaded; review your edit and save again.");
        } else {
          setError(result.error || "Could not save the trigger registry.");
        }
        return false;
      }
      await reload();
      return true;
    } catch (e) {
      setError(`Could not save triggers: ${e instanceof Error ? e.message : "service unavailable"}`);
      return false;
    } finally {
      setSaving(false);
    }
  };
  const startAdd = () => {
    setDraft(emptyTrigger(workflows, workspaces));
    setEditing("new");
    setError("");
    setNotice("");
  };
  const startEdit = (index: number) => {
    setDraft({ ...triggers[index], source: "watch-dir", origin: "config" });
    setEditing(index);
    setError("");
    setNotice("");
  };
  const saveDraft = async () => {
    const validation = triggerValidationError(draft);
    if (validation) {
      setError(validation);
      return;
    }
    const next = editing === "new"
      ? [...triggers, draft]
      : triggers.map((trigger, index) => index === editing ? draft : trigger);
    if (await persist(next)) {
      setEditing(null);
      setNotice(editing === "new" ? "Trigger created. It will scan on the next scheduler pass." : "Trigger updated.");
    }
  };
  const remove = async (index: number) => {
    if (!window.confirm("Remove this automatic trigger? Existing workflow runs are not affected.")) return;
    if (await persist(triggers.filter((_, i) => i !== index))) {
      if (editing === index) setEditing(null);
      setNotice("Trigger removed. Existing workflow runs were left intact.");
    }
  };
  const configCount = triggers.filter((trigger) => trigger.origin !== "workflow").length;
  const unsupportedConfigCount = triggers.filter((trigger) =>
    trigger.origin !== "workflow" && trigger.source !== "watch-dir" && trigger.source !== "proposals",
  ).length;
  const canEdit = editable && !registryError && !loadError && unsupportedConfigCount === 0;
  const atLimit = configCount >= maxRules;

  return (
    <div style={{ marginTop: 10, borderTop: "1px solid var(--sg-border-light)", paddingTop: 8 }}>
      <div
        onClick={onToggle}
        style={{ display: "flex", alignItems: "center", gap: 6, cursor: "pointer", userSelect: "none" }}
      >
        <span style={{ fontSize: 11, color: "var(--sg-text-hint)", width: 10 }}>{open ? "▾" : "▸"}</span>
        <span style={{ fontWeight: 600, fontSize: 13 }}>⚡ Triggers</span>
        <Badge label={`${triggers.length}`} variant="neutral" />
        <span style={{ marginLeft: "auto", fontSize: 11, color: "var(--sg-text-pale)" }}>automatic starts</span>
      </div>
      {open && (
        <div style={{ marginTop: 6 }}>
          <div style={{ fontSize: 11, color: "var(--sg-text-faint)", lineHeight: 1.45, marginBottom: 8 }}>
            Watch a Git repository folder for committed Markdown files and start a saved workflow for each new proposal.
          </div>
          {loadError && <div role="alert" style={triggerErrorStyle}>{loadError}</div>}
          {registryError && (
            <div role="alert" style={triggerErrorStyle}>
              The saved trigger registry is invalid and cannot be safely edited here: {registryError}
            </div>
          )}
          {unsupportedConfigCount > 0 && (
            <div role="alert" style={triggerErrorStyle}>
              {unsupportedConfigCount} config trigger{unsupportedConfigCount === 1 ? " uses" : "s use"} a source this workflow scanner cannot edit. Manage the registry in <code>aimee.yaml</code>; browser writes are disabled to preserve those rules exactly.
            </div>
          )}
          {!editable && !loadError && (
            <div style={{ fontSize: 11, color: "var(--sg-text-faint)", marginBottom: 8 }}>
              Only the appliance administrator can change automatic triggers. You can still inspect what is active.
            </div>
          )}
          {triggers.length === 0 ? (
            <div style={{ fontSize: 12, color: "var(--sg-text-hint)", lineHeight: 1.4 }}>
              No triggers configured — runs start from a manual submit (+ New proposal).
            </div>
          ) : (
            triggers.map((trigger, index) => (
              <div key={`${trigger.origin || "config"}-${trigger.source}-${trigger.workspace}-${trigger.template}-${index}`} style={{ marginBottom: 8 }}>
                <TriggerCard t={trigger} />
                {trigger.origin === "workflow" ? (
                  <div style={{ fontSize: 11, color: "var(--sg-text-faint)", marginTop: 4 }}>
                    Owned by this workflow’s <code>trigger.watch-dir</code> start node. Edit that node in Edit Workflows to change or disarm it.
                  </div>
                ) : canEdit && editing !== index ? (
                  <div style={{ display: "flex", gap: 6, marginTop: 4 }}>
                    <Button size="sm" onClick={() => startEdit(index)} disabled={saving || editing !== null}>Edit</Button>
                    <Button size="sm" onClick={() => remove(index)} disabled={saving || editing !== null}>Remove</Button>
                  </div>
                ) : null}
                {editing === index && (
                  <TriggerEditor
                    draft={draft}
                    onChange={(patch) => setDraft((current) => ({ ...current, ...patch }))}
                    workflows={workflows}
                    workspaces={workspaces}
                    saving={saving}
                    onSave={saveDraft}
                    onCancel={() => { setEditing(null); setError(""); }}
                  />
                )}
              </div>
            ))
          )}
          {editing === "new" && (
            <TriggerEditor
              draft={draft}
              onChange={(patch) => setDraft((current) => ({ ...current, ...patch }))}
              workflows={workflows}
              workspaces={workspaces}
              saving={saving}
              onSave={saveDraft}
              onCancel={() => { setEditing(null); setError(""); }}
            />
          )}
          {canEdit && editing === null && (
            <Button size="sm" onClick={startAdd} disabled={saving || atLimit} title={atLimit ? `At the ${maxRules}-trigger safety limit.` : "Create an automatic workflow trigger."}>
              + New trigger
            </Button>
          )}
          {atLimit && canEdit && <div style={{ fontSize: 11, color: "var(--sg-text-faint)", marginTop: 4 }}>The {maxRules}-trigger safety limit has been reached.</div>}
          {notice && <div role="status" style={{ color: "var(--sg-success-dark)", fontSize: 11, marginTop: 5 }}>{notice}</div>}
          {error && <div role="alert" style={triggerErrorStyle}>{error}</div>}
        </div>
      )}
    </div>
  );
}

function TriggerEditor({
  draft,
  onChange,
  workflows,
  workspaces,
  saving,
  onSave,
  onCancel,
}: {
  draft: Trigger;
  onChange: (patch: Partial<Trigger>) => void;
  workflows: string[];
  workspaces: WorkspaceOption[];
  saving: boolean;
  onSave: () => void;
  onCancel: () => void;
}) {
  const managed = workspaces.some((workspace) => workspace.value === draft.workspace);
  const availableWorkflows = workflows.includes(draft.template) || !draft.template
    ? workflows
    : [draft.template, ...workflows];
  return (
    <div style={{ border: "1px solid var(--sg-info-border)", background: "var(--sg-surface-alt)", borderRadius: 6, padding: 9, marginTop: 6 }}>
      <div style={{ fontSize: 12, fontWeight: 600, marginBottom: 7 }}>Watch for committed Markdown proposals</div>
      <div style={{ display: "grid", gap: 8 }}>
        {workspaces.length > 0 && (
          <TriggerField label="Managed repository" help="Choose a repository Aimee already manages, or use a custom checkout path.">
            <select
              aria-label="Managed repository"
              style={inp}
              value={managed ? draft.workspace : "__custom__"}
              onChange={(e) => onChange({ workspace: e.target.value === "__custom__" ? "" : e.target.value })}
            >
              <option value="__custom__">Custom server path…</option>
              {workspaces.map((workspace) => <option key={workspace.value} value={workspace.value}>{workspace.label}</option>)}
            </select>
          </TriggerField>
        )}
        {(!managed || workspaces.length === 0) && (
          <TriggerField label="Repository checkout" help="Absolute checkout path visible to the Aimee server, not a path on your browser device.">
            <input aria-label="Repository checkout" value={draft.workspace} placeholder="/srv/repos/my-project" style={inp} onChange={(e) => onChange({ workspace: e.target.value })} />
          </TriggerField>
        )}
        <TriggerField label="Workflow" help="The saved workflow started once for each new Markdown file.">
          <select aria-label="Workflow" value={draft.template} style={inp} onChange={(e) => onChange({ template: e.target.value })}>
            {!draft.template && <option value="">Choose a workflow…</option>}
            {availableWorkflows.map((workflow) => <option key={workflow} value={workflow}>{workflow}</option>)}
          </select>
        </TriggerField>
        <TriggerField label="Directory to watch" help="Repository-relative directory containing proposal Markdown files.">
          <input aria-label="Directory to watch" value={draft.event} placeholder="docs/proposals/pending" style={inp} onChange={(e) => onChange({ event: e.target.value })} />
        </TriggerField>
        <TriggerField label="Branch or Git ref (optional)" help="Blank follows the refreshed origin default branch. Branch names are resolved on the remote.">
          <input aria-label="Branch or Git ref (optional)" value={draft.schedule} placeholder="default branch" style={inp} onChange={(e) => onChange({ schedule: e.target.value })} />
        </TriggerField>
        <div style={{ display: "grid", gridTemplateColumns: "minmax(0, 1fr) minmax(0, 1fr)", gap: 8 }}>
          <TriggerField label="Run mode" help="Interactive records the mode; use a human gate in the workflow when approval must be mandatory.">
            <select aria-label="Run mode" value={draft.mode} style={inp} onChange={(e) => onChange({ mode: e.target.value })}>
              <option value="autonomous">Autonomous</option>
              <option value="interactive">Interactive metadata</option>
            </select>
          </TriggerField>
          <TriggerField label="Spend cap (optional)" help="Maximum provider spend for each admitted run; blank means the workflow default.">
            <input
              aria-label="Spend cap (optional)"
              type="number"
              min="0"
              step="0.01"
              value={draft.max_spend_usd ?? ""}
              placeholder="No extra cap"
              style={inp}
              onChange={(e) => onChange({ max_spend_usd: e.target.value === "" ? undefined : Number(e.target.value) })}
            />
          </TriggerField>
        </div>
      </div>
      <div style={{ fontSize: 11, color: "var(--sg-text-faint)", lineHeight: 1.4, marginTop: 8 }}>
        The scanner reads committed files from Git. Uncommitted files do not fire, and unchanged proposal content is deduplicated.
      </div>
      <div style={{ display: "flex", gap: 6, marginTop: 8 }}>
        <Button variant="primary" size="sm" onClick={onSave} disabled={saving}>{saving ? "Saving…" : "Save trigger"}</Button>
        <Button size="sm" onClick={onCancel} disabled={saving}>Cancel</Button>
      </div>
    </div>
  );
}

function TriggerField({ label, help, children }: { label: string; help: string; children: React.ReactNode }) {
  return (
    <label title={help} style={{ display: "grid", gap: 3, fontSize: 11, color: "var(--sg-text-muted)" }}>
      <span style={{ fontWeight: 600 }}>{label}</span>
      {children}
      <span style={{ color: "var(--sg-text-faint)", lineHeight: 1.25 }}>{help}</span>
    </label>
  );
}

const triggerErrorStyle: React.CSSProperties = { color: "var(--sg-danger-dark)", background: "var(--sg-danger-bg)", border: "1px solid var(--sg-danger-bg)", borderRadius: 4, padding: "5px 7px", fontSize: 11, marginTop: 5, marginBottom: 5 };

// One trigger rule as a compact card: what fires it (source + event/schedule),
// which workflow it starts, how it runs (mode), and where (workspace).
function TriggerCard({ t }: { t: Trigger }) {
  const isCron = t.source === "cron";
  const isWatch = t.source === "watch-dir" || t.source === "proposals";
  // The "fires when" phrase, per source: a watched dir, a cron schedule, else the raw event.
  const fires = isCron
    ? `cron ${t.schedule || "(unset)"}`
    : isWatch
      ? `watches ${t.event || "docs/proposals/pending"}`
      : t.event || t.source;
  const interactive = t.mode === "interactive";
  return (
    <div
      style={{
        border: "1px solid var(--sg-surface-active)",
        borderRadius: 6,
        padding: "6px 8px",
        marginBottom: 4,
        background: "var(--sg-surface-alt)",
      }}
    >
      <div style={{ display: "flex", alignItems: "center", gap: 6, flexWrap: "wrap" }}>
        <Badge label={t.source} variant="running" />
        <span style={{ fontSize: 12, color: "var(--sg-text-muted)", overflowWrap: "anywhere" }}>{fires}</span>
      </div>
      <div style={{ display: "flex", alignItems: "center", gap: 6, marginTop: 4, flexWrap: "wrap" }}>
        <span style={{ fontSize: 11, color: "var(--sg-text-hint)" }}>→</span>
        <span style={{ fontSize: 12, fontWeight: 600 }}>{t.template || "(no workflow)"}</span>
        <Badge
          label={interactive ? "interactive" : "autonomous"}
          variant={interactive ? "warning" : "success"}
        />
      </div>
      {t.last_error && <div style={{ marginTop: 4, color: "var(--sg-danger-dark)", fontSize: 11 }}>{t.last_error}</div>}
      {t.workspace && (
        <div style={{ fontSize: 11, color: "var(--sg-text-pale)", fontFamily: "monospace", marginTop: 3, overflowWrap: "anywhere" }}>
          {t.workspace}
          {typeof t.max_spend_usd === "number" && t.max_spend_usd > 0
            ? ` · cap $${t.max_spend_usd.toFixed(2)}`
            : ""}
        </div>
      )}
    </div>
  );
}
