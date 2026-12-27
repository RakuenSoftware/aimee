/* Models: model selection, limits, prices, and routing configuration. */
import { useEffect, useState, useCallback } from "react";
import { Panel, Badge, Spinner, InlineStatus, Button } from "@rakuensoftware/smoothgui";
import PrimaryChooser from "../setup/PrimaryChooser";
import AddProviderModel from "../providers/AddProviderModel";
import { ModelCard } from "./models/ModelCard";
import { ModelEditModal } from "./models/ModelEditModal";
import {
  getJSON,
  postArgs,
  type ModelCfg,
  type ModelStats,
  type ProbeResult,
  type ProbeState,
} from "./models/modelTypes";

export default function Models() {
  const [models, setModels] = useState<ModelCfg[]>([]);
  const [stats, setStats] = useState<Record<string, ModelStats>>({});
  const [probes, setProbes] = useState<Record<string, ProbeState>>({});
  const [loading, setLoading] = useState(false);
  const [status, setStatus] = useState<{ kind: "ok" | "err"; msg: string } | null>(
    null,
  );
  const [showAdd, setShowAdd] = useState(false);
  // The model currently open in the Edit modal (null = closed). ALL mutations —
  // config fields, roles/personas binding, enable, remove — happen there; the base
  // list is read-only so a binding can never change from a stray click.
  const [editing, setEditing] = useState<ModelCfg | null>(null);
  // The known role + persona vocabularies, offered (with "all") when assigning
  // a model's roles/personas so they match what personas declare.
  const [knownRoles, setKnownRoles] = useState<string[]>([]);
  const [knownPersonas, setKnownPersonas] = useState<string[]>([]);

  const refresh = useCallback(() => {
    setLoading(true);
    getJSON<{ role_templates?: string[] }>("/api/roles")
      .then((d) => setKnownRoles((d.role_templates || []).slice().sort()))
      .catch(() => setKnownRoles([]));
    getJSON<{ personas?: { name: string }[] }>("/api/chat/personas")
      .then((d) => setKnownPersonas((d.personas || []).map((p) => p.name)))
      .catch(() => setKnownPersonas([]));
    Promise.all([
      // `agents` is the pre-rename key; read either so this page also works
      // against a server that has not been upgraded yet.
      getJSON<{ models?: ModelCfg[]; agents?: ModelCfg[] }>("/api/models")
        .then((d) => setModels(d.models || d.agents || []))
        .catch((error) => setStatus({ kind: "err", msg: error instanceof Error ? error.message : "Model service unavailable" })),
      getJSON<{ stats: ModelStats[] }>("/api/models/stats")
        .then((d) => {
          const map: Record<string, ModelStats> = {};
          for (const s of d.stats || []) map[s.name] = s;
          setStats(map);
        })
        .catch(() => setStats({})),
    ]).finally(() => setLoading(false));
  }, []);

  useEffect(() => {
    refresh();
  }, [refresh]);

  const probe = useCallback(async (name: string) => {
    setProbes((p) => ({ ...p, [name]: { status: "probing" } }));
    try {
      const res = await postArgs<ProbeResult>("/api/models/probe", [name]);
      if (res.error) {
        setProbes((p) => ({ ...p, [name]: { status: "down", msg: res.error } }));
        return;
      }
      // Catalog/configuration metadata is not evidence of model execution.
      const tested = res.execution_tested !== false && typeof res.execution_ok === "boolean";
      setProbes((p) => ({
        ...p,
        [name]: {
          status: !tested ? "not-tested" : res.execution_ok ? "ok" : "down",
          latency_ms: res.latency_ms,
          msg: res.execution_error || res.execution_message || res.model_probe,
        },
      }));
    } catch {
      setProbes((p) => ({ ...p, [name]: { status: "down", msg: "probe failed" } }));
    }
  }, []);

  const probeAll = useCallback(() => {
    for (const m of models) void probe(m.name);
  }, [models, probe]);

  // Keep the modal's view of the model in sync after a save-triggered refresh so
  // it reflects the persisted record (and closes cleanly if the model was removed).
  useEffect(() => {
    if (!editing) return;
    const fresh = models.find((m) => m.name === editing.name);
    if (!fresh) setEditing(null);
    else if (fresh !== editing) setEditing(fresh);
  }, [models, editing]);

  return (
    <div style={{ padding: 16, fontFamily: "system-ui", height: "100%", overflow: "auto" }}>
      <div style={{ display: "flex", flexWrap: "wrap", alignItems: "center", gap: 10, marginBottom: 12 }}>
        <strong style={{ fontSize: 18 }}>Models</strong>
        <Badge label={`${models.length}`} variant="neutral" />
        <Button onClick={refresh} size="md" title="Reload the model list and run stats.">
          Refresh
        </Button>
        <Button onClick={probeAll} size="md" disabled={!models.length} title="Test live reachability of every configured model.">
          Probe all
        </Button>
        <Button
          variant="primary"
          size="md"
          onClick={() => setShowAdd((v) => !v)}
          title="Show or hide the form for adding a new model."
        >
          {showAdd ? "Close" : "+ Add model"}
        </Button>
        <Spinner loading={loading} text="loading…" />
        <InlineStatus status={status} />
      </div>

      {showAdd && (
        <AddModel
          onDone={(msg, ok) => {
            setStatus({ kind: ok ? "ok" : "err", msg });
            if (ok) {
              setShowAdd(false);
              refresh();
            }
          }}
        />
      )}

      <div style={{ display: "grid", gap: 10, marginTop: 12 }}>
        {models.length === 0 && !loading && (
          <div style={{ color: "var(--sg-text-faint)", fontSize: 14 }}>
            No models configured. Add one to get started.
          </div>
        )}
        {models.map((m) => (
          <ModelCard
            key={m.name}
            cfg={m}
            stats={stats[m.name]}
            probe={probes[m.name]}
            onProbe={probe}
            onEdit={setEditing}
          />
        ))}
      </div>

      {editing && (
        <ModelEditModal
          key={`${editing.name}:${editing.provider}:${editing.model}:${editing.endpoint}:${editing.enabled}:${editing.cost_tier}:${editing.reasoning_effort}`}
          cfg={editing}
          knownRoles={knownRoles}
          knownPersonas={knownPersonas}
          onClose={() => setEditing(null)}
          onSaved={refresh}
          onStatus={(msg, ok) => setStatus({ kind: ok ? "ok" : "err", msg })}
        />
      )}
    </div>
  );
}

/* Saved connections are the normal add flow. Keep subscription authentication
 * available here as well as in the initial setup wizard. */
function AddModel({ onDone }: { onDone: (msg: string, ok: boolean) => void }) {
  const [subscription, setSubscription] = useState(false);
  return <Panel title="Add model">
    <div style={{ padding: 12 }}>
      <Button onClick={() => setSubscription(v => !v)}>{subscription ? "Use a saved provider" : "Connect a subscription or new account"}</Button>
      {subscription ? <PrimaryChooser mode="delegate" onConfigured={provider => onDone(`added ${provider} model`, true)} /> : <AddProviderModel onDone={onDone} />}
    </div>
  </Panel>;
}
