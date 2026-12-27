import { useMemo, useState, type ReactNode } from "react";
import { Button } from "@rakuensoftware/smoothgui";
import Modal from "../../components/TitledModal";
import { PROVIDERS, btnSmall, inp, postArgs, type ModelCfg } from "./modelTypes";

function L({ label, title, children }: { label: string; title?: string; children: ReactNode }) {
  return (
    <label style={{ display: "block", fontSize: 12 }} title={title}>
      <span style={{ color: "var(--sg-text-faint)", display: "block", marginBottom: 2 }}>{label}</span>
      {children}
    </label>
  );
}

// Editable multi-select of tokens (roles or personas) as toggleable chips, fully
// controlled by the parent (the Edit modal saves the whole set on Save). The "all"
// wildcard is always offered; free selection keeps models matched to what personas
// declare.
function ChipSelect({
  label,
  selected,
  options,
  onChange,
  emptyHint,
  hint,
}: {
  label: string;
  selected: string[];
  options: string[];
  onChange: (v: string[]) => void;
  emptyHint?: string;
  hint?: string;
}) {
  const all = useMemo(() => {
    const s = new Set<string>(["all", ...options, ...selected]);
    return Array.from(s);
  }, [options.join(","), selected.join(",")]);
  const toggle = (r: string) =>
    onChange(selected.includes(r) ? selected.filter((x) => x !== r) : [...selected, r]);
  return (
    <div style={{ margin: "10px 0 2px" }}>
      <div style={{ display: "flex", alignItems: "center", gap: 8 }}>
        <span style={{ color: "var(--sg-text-faint)", fontSize: 12 }}>{label}</span>
        {selected.length === 0 && emptyHint && (
          <span style={{ color: "var(--sg-text-pale)", fontSize: 11 }}>{emptyHint}</span>
        )}
      </div>
      <div style={{ display: "flex", flexWrap: "wrap", gap: 4, marginTop: 3 }}>
        {all.map((r) => {
          const on = selected.includes(r);
          return (
            <button
              key={r}
              onClick={() => toggle(r)}
              title={hint}
              style={{
                ...btnSmall,
                padding: "1px 7px",
                background: on ? (r === "all" ? "var(--sg-danger-dark)" : "var(--sg-success-dark)") : "var(--sg-surface)",
                color: on ? "var(--sg-surface)" : "var(--sg-text-muted)",
                fontWeight: r === "all" ? 600 : 400,
              }}
            >
              {r}
            </button>
          );
        })}
      </div>
    </div>
  );
}

/* Per-model Edit modal: edit ALL aspects; the one place binding changes are
   made. Saves via a single surgical POST /api/models/set. */
export function ModelEditModal({
  cfg,
  knownRoles,
  knownPersonas,
  onClose,
  onSaved,
  onStatus,
}: {
  cfg: ModelCfg;
  knownRoles: string[];
  knownPersonas: string[];
  onClose: () => void;
  onSaved: () => void;
  onStatus: (msg: string, ok: boolean) => void;
}) {
  const [provider, setProvider] = useState(cfg.provider || "openai");
  const [model, setModel] = useState(cfg.model || "");
  const [endpoint, setEndpoint] = useState(cfg.endpoint || "");
  const [costTier, setCostTier] = useState(String(cfg.cost_tier ?? 0));
  const [maxTurns, setMaxTurns] = useState(String(cfg.max_turns ?? -1));
  const [maxParallel, setMaxParallel] = useState(String(cfg.max_parallel ?? 0));
  const [contextWindow, setContextWindow] = useState(String(cfg.context_window ?? 0));
  const [maxOutput, setMaxOutput] = useState(String(cfg.max_output || ""));
  const [priceIn, setPriceIn] = useState(cfg.price_in_declared ? String(cfg.price_in_per_mtok ?? 0) : "");
  const [priceOut, setPriceOut] = useState(cfg.price_out_declared ? String(cfg.price_out_per_mtok ?? 0) : "");
  const [priceCached, setPriceCached] = useState(cfg.price_cached_declared ? String(cfg.price_cached_per_mtok ?? 0) : "");
  const [tools, setTools] = useState(!!cfg.tools_enabled);
  const [enabled, setEnabled] = useState(!!cfg.enabled);
  const [primaryOnly, setPrimaryOnly] = useState(!!cfg.primary_only);
  const [roles, setRoles] = useState<string[]>(cfg.roles || []);
  const [personas, setPersonas] = useState<string[]>(cfg.personas || []);
  const [effort, setEffort] = useState(cfg.reasoning_effort || "");
  const [apiKey, setApiKey] = useState("");
  const [busy, setBusy] = useState(false);
  const [err, setErr] = useState("");

  const cliProvider = provider === "claude" || provider === "claude-code";

  const save = async () => {
    setBusy(true);
    setErr("");
    // One surgical set carrying every editable field. The server patches only what
    // is passed; an empty role selection remains empty, while personas empty resets
    // to "all".
    const args = [
      cfg.name,
      "--model", model.trim(),
      ...(!cfg.registration ? ["--provider", provider, "--endpoint", endpoint.trim()] : []),
      "--cost-tier", costTier || "0",
      "--max-turns", maxTurns || "-1",
      "--max-parallel", maxParallel || "0",
      "--context-window", contextWindow || "0",
      "--max-output", maxOutput.trim() || "0",
      "--price-in", priceIn.trim(),
      "--price-out", priceOut.trim(),
      "--price-cached", priceCached.trim(),
      "--tools", tools ? "on" : "off",
      "--enabled", enabled ? "true" : "false",
      "--primary-only", primaryOnly ? "on" : "off",
      "--roles", roles.join(","),
      "--personas", personas.join(","),
      "--effort", effort || "default",
    ];
    if (!cfg.registration && apiKey.trim()) args.push("--key", apiKey.trim());
    try {
      const res = await postArgs<{ error?: string }>("/api/models/set", args);
      if (res.error) setErr(res.error);
      else {
        onStatus(`${cfg.name} saved`, true);
        onSaved();
        onClose();
      }
    } catch {
      setErr("save failed");
    } finally {
      setBusy(false);
    }
  };

  const remove = async () => {
    if (!confirm(`Remove model “${cfg.name}”? This edits the model roster on disk.`)) return;
    setBusy(true);
    setErr("");
    try {
      const res = await postArgs<{ error?: string }>("/api/models/remove", [cfg.name]);
      if (res.error) setErr(res.error);
      else {
        onStatus(`removed ${cfg.name}`, true);
        onSaved();
        onClose();
      }
    } catch {
      setErr("remove failed");
    } finally {
      setBusy(false);
    }
  };

  return (
    <Modal
      open
      onClose={onClose}
      title="Edit model"
      headerExtra={<span style={{ fontSize: 13, color: "var(--sg-text-secondary)", fontFamily: "monospace" }}>{cfg.name}</span>}
      size="lg"
    >
      <div style={{ display: "grid", gridTemplateColumns: "1fr 1fr", gap: 10 }}>
        <L label="provider" title="The backend provider used to run this model.">
          <select value={provider} onChange={(e) => setProvider(e.target.value)} style={inp} disabled={busy || !!cfg.registration}>
            {(PROVIDERS.includes(provider) ? PROVIDERS : [provider, ...PROVIDERS]).map((p) => (
              <option key={p} value={p}>
                {p}
              </option>
            ))}
          </select>
        </L>
        <L label="model" title="The model identifier this entry calls.">
          <input value={model} onChange={(e) => setModel(e.target.value)} style={inp} disabled={busy} />
        </L>
        <L
          label={cliProvider ? "endpoint (optional for CLI)" : "endpoint"}
          title="API base URL for this model; optional for CLI providers."
        >
          <input
            value={endpoint}
            onChange={(e) => setEndpoint(e.target.value)}
            style={inp}
            placeholder="https://host:port/v1"
            disabled={busy || !!cfg.registration}
          />
        </L>
        <L label="cost tier" title="Relative cost tier used when routing picks a model.">
          <input type="number" value={costTier} onChange={(e) => setCostTier(e.target.value)} style={inp} min={0} disabled={busy} />
        </L>
        <L label="max turns (-1 = default)" title="Cap on turns per run for this model; -1 uses the default.">
          <input type="number" value={maxTurns} onChange={(e) => setMaxTurns(e.target.value)} style={inp} disabled={busy} />
        </L>
        <L label="max parallel" title="Maximum number of concurrent runs of this model.">
          <input type="number" value={maxParallel} onChange={(e) => setMaxParallel(e.target.value)} style={inp} min={0} disabled={busy} />
        </L>
        <L label="context window (tok, 0 = auto)" title="Context window in tokens; 0 auto-detects.">
          <input type="number" value={contextWindow} onChange={(e) => setContextWindow(e.target.value)} style={inp} min={0} disabled={busy} />
        </L>
        <L label="max output (tokens, blank = auto)">
          <input type="number" min={0} value={maxOutput} onChange={e => setMaxOutput(e.target.value)} style={inp} disabled={busy} />
        </L>
        <L label="reasoning effort" title="Default reasoning effort sent when a request does not specify one.">
          <select value={effort} onChange={(e) => setEffort(e.target.value)} style={inp} disabled={busy}>
            <option value="">default (model/server)</option>
            <option value="none">none</option>
            <option value="minimal">minimal</option>
            <option value="low">low</option>
            <option value="medium">medium</option>
            <option value="high">high</option>
            <option value="xhigh">xhigh</option>
            <option value="max">max</option>
          </select>
        </L>
        <L label="input price ($/Mtok, blank = not stated)">
          <input type="number" min={0} step="any" value={priceIn} onChange={e => setPriceIn(e.target.value)} style={inp} disabled={busy} />
        </L>
        <L label="output price ($/Mtok, blank = not stated)">
          <input type="number" min={0} step="any" value={priceOut} onChange={e => setPriceOut(e.target.value)} style={inp} disabled={busy} />
        </L>
        <L label="cached-read price ($/Mtok, blank = not stated)">
          <input type="number" min={0} step="any" value={priceCached} onChange={e => setPriceCached(e.target.value)} style={inp} disabled={busy} />
        </L>
        {!cfg.registration && <L label="API key (blank = keep current)" title="Set an API key or $ENV_VAR reference; leave blank to keep the current key.">
          <input
            type="password"
            value={apiKey}
            onChange={(e) => setApiKey(e.target.value)}
            style={inp}
            placeholder="sk-…  or  $ENV_VAR"
            disabled={busy}
          />
        </L>}
      </div>

      <div style={{ display: "flex", gap: 20, marginTop: 10 }}>
        <label
          style={{ display: "flex", alignItems: "center", gap: 6, fontSize: 13, color: "var(--sg-text-muted)" }}
          title="Whether this model is available for routing."
        >
          <input type="checkbox" checked={enabled} onChange={(e) => setEnabled(e.target.checked)} disabled={busy} />
          enabled
        </label>
        <label
          style={{ display: "flex", alignItems: "center", gap: 6, fontSize: 13, color: "var(--sg-text-muted)" }}
          title="Whether this model is allowed to use tools."
        >
          <input type="checkbox" checked={tools} onChange={(e) => setTools(e.target.checked)} disabled={busy} />
          tools enabled
        </label>
        <label
          style={{ display: "flex", alignItems: "center", gap: 6, fontSize: 13, color: "var(--sg-text-muted)" }}
          title="When on, this model can only be the primary — it is never routed as a delegate. Recommended for a Claude subscription (ToS)."
        >
          <input type="checkbox" checked={primaryOnly} onChange={(e) => setPrimaryOnly(e.target.checked)} disabled={busy} />
          primary only
        </label>
      </div>

      <ChipSelect
        label="roles"
        selected={roles}
        options={knownRoles}
        onChange={setRoles}
        hint="Toggle whether this model serves this role."
      />
      <ChipSelect
        label="personas"
        selected={personas}
        options={knownPersonas}
        onChange={setPersonas}
        emptyHint="(none set = all)"
        hint="Toggle whether this model is bound to this persona (none set = all)."
      />

      {err && <div style={{ fontSize: 12, color: "var(--sg-danger-dark)", marginTop: 8 }}>{err}</div>}

      <div style={{ display: "flex", alignItems: "center", gap: 10, marginTop: 14 }}>
        <Button
          variant="primary"
          size="md"
          onClick={() => void save()}
          disabled={busy}
          title="Save all changes to this model."
        >
          {busy ? "Saving…" : "Save"}
        </Button>
        <Button onClick={onClose} disabled={busy} size="md" title="Discard changes and close the editor.">
          Cancel
        </Button>
        <Button
          variant="danger"
          size="md"
          onClick={() => void remove()}
          disabled={busy}
          style={{ marginLeft: "auto" }}
          title="Remove this model from the roster."
        >
          Remove model
        </Button>
      </div>
    </Modal>
  );
}
