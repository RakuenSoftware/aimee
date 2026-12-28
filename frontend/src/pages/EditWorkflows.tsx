import { useEffect, useState, useCallback, useRef } from "react";
import { Panel, Badge, Spinner, InlineStatus, Button } from "@rakuensoftware/smoothgui";
import SessionProjectPicker from "../components/SessionProjectPicker";
import { isValidIdentifier } from "../shared/format";
import {
  ARTIFACT_TYPES,
  FOREACH_BLOCK,
  NODE_H,
  NODE_W,
  autoLayout,
  childWorkflowName,
  emitWorkflowYaml,
  nodeTitle,
  participantSummary,
  type BlockDef,
  type DefResponse,
  type DefRow,
  type GNode,
  type GraphDef,
  type ModelInfo,
  type PersonaInfo,
} from "./edit-workflows/GraphHelpers";
import { NodeInspector, row, lbl, inp } from "./edit-workflows/NodeInspector";
import { apiGetJson as getJSON, apiPostJson as postJSON, apiSendJson as sendJSON } from "../api/client";

// A custom delegate block being created/edited in the block editor.
interface BlockForm {
  name: string;
  consumes: string;
  produces: string;
  persona: string;
  prompt: string;
  isNew: boolean;
}

export default function EditWorkflows() {
  const [defs, setDefs] = useState<DefRow[]>([]);
  const [blocks, setBlocks] = useState<BlockDef[]>([]);
  const [editable, setEditable] = useState(false);
  const [graph, setGraph] = useState<GraphDef | null>(null);
  const [version, setVersion] = useState("");
  const [pos, setPos] = useState<Record<string, { x: number; y: number }>>({});
  const [selected, setSelected] = useState<string | null>(null);
  const [status, setStatus] = useState<{
    kind: "ok" | "err" | "info";
    msg: string;
  } | null>(null);
  const [loading, setLoading] = useState(false);
  const [personas, setPersonas] = useState<PersonaInfo[]>([]);
  const [editBlock, setEditBlock] = useState<BlockForm | null>(null);
  const [blockStatus, setBlockStatus] = useState<string>("");
  const [agents, setAgents] = useState<ModelInfo[]>([]);
  const drag = useRef<{ id: string; dx: number; dy: number } | null>(null);
  const dragCleanup = useRef<(() => void) | null>(null);
  const openSeqRef = useRef(0);
  const mountedRef = useRef(true);

  const refreshLists = useCallback((signal?: AbortSignal) => {
    getJSON<{ defs: DefRow[] }>("/api/workflow/defs", signal ? { signal } : undefined)
      .then((d) => { if (mountedRef.current && !signal?.aborted) setDefs(d.defs || []); })
      .catch(() => {});
  }, []);

  const refreshBlocks = useCallback((signal?: AbortSignal) => {
    getJSON<{ blocks: BlockDef[]; editable?: boolean }>("/api/workflow/blocks", signal ? { signal } : undefined)
      .then((d) => {
        if (!mountedRef.current || signal?.aborted) return;
        setBlocks(d.blocks || []);
        setEditable(d.editable === true);
      })
      .catch(() => {
        if (!mountedRef.current || signal?.aborted) return;
        setBlocks([]);
        setEditable(false);
      });
  }, []);

  // The persona list feeds both the per-step persona pickers and the manager;
  // refreshed after any persona create/edit/delete.
  const refreshPersonas = useCallback((signal?: AbortSignal) => {
    getJSON<{ personas: PersonaInfo[] }>("/api/chat/personas", signal ? { signal } : undefined)
      .then((d) => { if (mountedRef.current && !signal?.aborted) setPersonas(d.personas || []); })
      .catch(() => {});
  }, []);

  useEffect(() => {
    mountedRef.current = true;
    const controller = new AbortController();
    refreshBlocks(controller.signal);
    // Delegate suggestions: configured models. Free text is also accepted, so an
    // empty list (no models configured) never blocks assigning a delegate.
    getJSON<{ models?: ModelInfo[]; agents?: ModelInfo[] }>("/api/models", { signal: controller.signal })
      .then((d) => { if (mountedRef.current && !controller.signal.aborted) setAgents(d.models || d.agents || []); })
      .catch(() => {});
    refreshPersonas(controller.signal);
    refreshLists(controller.signal);
    return () => {
      mountedRef.current = false;
      controller.abort();
      dragCleanup.current?.();
      dragCleanup.current = null;
    };
  }, [refreshBlocks, refreshLists, refreshPersonas]);

  const openDef = useCallback((name: string) => {
    const seq = ++openSeqRef.current;
    setLoading(true);
    getJSON<DefResponse>(`/api/workflow/defs/${encodeURIComponent(name)}`)
      .then((d) => {
        if (!mountedRef.current || seq !== openSeqRef.current) return;
        if (d.error && !d.def) {
          setStatus({ kind: "err", msg: d.error });
          return;
        }
        setGraph(d.def);
        setVersion(d.version);
        setPos(autoLayout(d.def));
        setSelected(null);
        setStatus(d.valid ? null : { kind: "err", msg: d.error || "invalid" });
      })
      .catch((err) => {
        if (!mountedRef.current || seq !== openSeqRef.current) return;
        setStatus({ kind: "err", msg: err instanceof Error ? err.message : "could not load workflow" });
      })
      .finally(() => {
        if (mountedRef.current && seq === openSeqRef.current) setLoading(false);
      });
  }, []);

  const newDef = useCallback(() => {
    const name = prompt("New workflow name (a-z, 0-9, -_ . ):", "my-workflow");
    if (!name) return;
    const g: GraphDef = {
      name,
      start: "draft",
      nodes: [
        {
          id: "draft",
          block: "author.proposal",
          custom: false,
          produces: "proposal",
          in: [],
        },
      ],
    };
    setGraph(g);
    setVersion("");
    setPos(autoLayout(g));
    setSelected("draft");
    setStatus({ kind: "info", msg: "new workflow (unsaved)" });
  }, []);

  const mutate = useCallback((fn: (g: GraphDef) => GraphDef) => {
    setGraph((g) => (g ? fn(structuredClone(g)) : g));
  }, []);

  const addNode = useCallback(
    (b: BlockDef) => {
      if (!graph) return;
      let i = 1;
      let id = b.name.replace(/[^a-z0-9]+/gi, "_");
      while (graph.nodes.some((n) => n.id === id))
        id = `${b.name.replace(/[^a-z0-9]+/gi, "_")}_${i++}`;
      const node: GNode = {
        id,
        block: b.name,
        custom: b.custom,
        produces: b.produces,
        in: [],
      };
      setPos((p) => ({ ...p, [id]: { x: 60, y: 60 } }));
      mutate((g) => {
        g.nodes.push(node);
        if (!g.start) g.start = id;
        return g;
      });
      setSelected(id);
    },
    [graph, mutate],
  );

  // ---- custom block editor (delegate blocks; same CRUD pattern as personas) ----
  const newBlock = useCallback(() => {
    setBlockStatus("");
    setEditBlock({
      name: "",
      consumes: "none",
      produces: "branch",
      persona: "",
      prompt: "",
      isNew: true,
    });
  }, []);

  const editExistingBlock = useCallback((b: BlockDef) => {
    setBlockStatus("");
    setEditBlock({
      name: b.name,
      consumes: b.consumes || "none",
      produces: b.produces || "branch",
      persona: b.persona || "",
      prompt: b.prompt || "",
      isNew: false,
    });
  }, []);

  const saveBlock = useCallback(async () => {
    if (!editBlock) return;
    if (!editable) {
      setBlockStatus("administrator access is required to save custom blocks");
      return;
    }
    const name = editBlock.name.trim();
    if (!isValidIdentifier(name, true)) {
      setBlockStatus("name must be alphanumeric, - _ or .");
      return;
    }
    if (!editBlock.persona.trim() || !editBlock.prompt.trim()) {
      setBlockStatus("a persona and a prompt are required");
      return;
    }
    try {
      const { status: st } = await sendJSON(
        "PUT",
        `/api/workflow/blocks/${encodeURIComponent(name)}`,
        {
          consumes: editBlock.consumes,
          produces: editBlock.produces,
          persona: editBlock.persona,
          prompt: editBlock.prompt,
        },
      );
      if (st >= 200 && st < 300) {
        setBlockStatus("");
        setEditBlock(null);
        refreshBlocks();
        refreshLists();
      } else {
        setBlockStatus(`save failed (${st})`);
      }
    } catch {
      setBlockStatus("save failed");
    }
  }, [editBlock, editable, refreshBlocks, refreshLists]);

  const deleteBlock = useCallback(async () => {
    if (!editBlock || editBlock.isNew) {
      setEditBlock(null);
      return;
    }
    if (!editable) {
      setBlockStatus("administrator access is required to delete custom blocks");
      return;
    }
    if (!window.confirm(`Delete custom block “${editBlock.name}”?`)) return;
    try {
      const { status: st } = await sendJSON(
        "DELETE",
        `/api/workflow/blocks/${encodeURIComponent(editBlock.name)}`,
      );
      if (st >= 200 && st < 300) {
        setEditBlock(null);
        refreshBlocks();
        refreshLists();
      } else {
        setBlockStatus(`delete failed (${st})`);
      }
    } catch {
      setBlockStatus("delete failed");
    }
  }, [editBlock, editable, refreshBlocks, refreshLists]);

  const deleteNode = useCallback(
    (id: string) => {
      mutate((g) => {
        g.nodes = g.nodes.filter((n) => n.id !== id);
        for (const n of g.nodes) {
          if (n.next === id) n.next = undefined;
          if (n.on_pass === id) n.on_pass = undefined;
          if (n.on_fail === id) n.on_fail = undefined;
          n.in = n.in.filter((b) => b.producer !== id);
        }
        if (g.start === id) g.start = g.nodes[0]?.id ?? "";
        return g;
      });
      setSelected(null);
    },
    [mutate],
  );

  const validate = useCallback(async () => {
    if (!graph) return;
    try {
      const res = await postJSON<DefResponse>("/api/workflow/validate", {
        yaml: emitWorkflowYaml(graph),
      });
      if (res.data.valid)
        setStatus({
          kind: "ok",
          msg: `valid · version ${res.data.version.slice(0, 12)}`,
        });
      else setStatus({ kind: "err", msg: res.data.error || "invalid" });
    } catch {
      setStatus({ kind: "err", msg: "validation failed" });
    }
  }, [graph]);

  const save = useCallback(async () => {
    if (!graph) return;
    if (!editable) {
      setStatus({ kind: "err", msg: "administrator access is required to save workflows" });
      return;
    }
    try {
      const res = await postJSON<{
        name?: string;
        version?: string;
        error?: string;
        current_version?: string;
      }>("/api/workflow/save", {
        name: graph.name,
        yaml: emitWorkflowYaml(graph),
        prev_version: version,
      });
      if (res.status === 200 && res.data.version) {
        setVersion(res.data.version);
        setStatus({
          kind: "ok",
          msg: `saved · version ${res.data.version.slice(0, 12)}`,
        });
        refreshLists();
      } else if (res.status === 409) {
        setStatus({
          kind: "err",
          msg: `conflict: on-disk version ${(res.data.current_version || "").slice(0, 12) || "differs"} — reload first`,
        });
      } else {
        setStatus({
          kind: "err",
          msg: res.data.error || `save failed (${res.status})`,
        });
      }
    } catch {
      setStatus({ kind: "err", msg: "save failed" });
    }
  }, [editable, graph, version, refreshLists]);

  /* node dragging: attach window listeners only while a drag is active, rAF-throttled */
  const onNodeDown = (id: string, e: React.MouseEvent) => {
    e.stopPropagation();
    setSelected(id);
    dragCleanup.current?.();
    const p = pos[id] || { x: 0, y: 0 };
    drag.current = { id, dx: e.clientX - p.x, dy: e.clientY - p.y };
    let rafId: number | null = null;
    let pendingPoint: { x: number; y: number } | null = null;
    const flushPos = () => {
      rafId = null;
      if (!drag.current || !pendingPoint) return;
      const dragId = drag.current.id;
      const nextPoint = pendingPoint;
      pendingPoint = null;
      setPos((prev) => ({ ...prev, [dragId]: nextPoint }));
    };
    const move = (ev: MouseEvent) => {
      if (!drag.current) return;
      const { dx, dy } = drag.current;
      pendingPoint = {
        x: Math.max(0, ev.clientX - dx),
        y: Math.max(0, ev.clientY - dy),
      };
      if (rafId === null) rafId = requestAnimationFrame(flushPos);
    };
    const cleanup = () => {
      if (rafId !== null) {
        cancelAnimationFrame(rafId);
        rafId = null;
      }
      pendingPoint = null;
      drag.current = null;
      window.removeEventListener("mousemove", move);
      window.removeEventListener("mouseup", cleanup);
      if (dragCleanup.current === cleanup) dragCleanup.current = null;
    };
    dragCleanup.current = cleanup;
    window.addEventListener("mousemove", move);
    window.addEventListener("mouseup", cleanup);
  };

  const sel = graph?.nodes.find((n) => n.id === selected) || null;

  const center = (id: string) => {
    const p = pos[id];
    return p ? { x: p.x + NODE_W / 2, y: p.y + NODE_H / 2 } : { x: 0, y: 0 };
  };

  // Size the SVG to the actual node extents (plus a margin) so the overflow box
  // can scroll to every node. A fixed 1600×1000 canvas clipped the scroll region,
  // so deep workflows (x grows ~230px/depth) or nodes dragged right/down became
  // unreachable. Keep a floor so a small graph still fills the viewport.
  const CANVAS_PAD = 80;
  let canvasW = 1600;
  let canvasH = 1000;
  if (graph) {
    for (const n of graph.nodes) {
      const p = pos[n.id];
      if (!p) continue;
      canvasW = Math.max(canvasW, p.x + NODE_W + CANVAS_PAD);
      canvasH = Math.max(canvasH, p.y + NODE_H + CANVAS_PAD);
    }
  }

  return (
    <div style={{ display: "flex", flexDirection: "column", height: "100%" }}>
      <SessionProjectPicker />
      <datalist id="wf-persona-opts">
        {personas.map((p) => (
          <option key={p.name} value={p.name} />
        ))}
      </datalist>
      <datalist id="wf-delegate-opts">
        {/* "$random" picks a random enabled roster agent at run time. */}
        <option value="$random">Random (pick a delegate at random)</option>
        {agents.map((a) => (
          <option key={a.name} value={a.name} />
        ))}
      </datalist>
      <div
        style={{
          display: "flex",
          gap: 12,
          // Fill the remaining height below the project bar. minWidth:0 on the
          // center keeps the 1600px canvas from collapsing the side rails.
          flex: 1,
          minHeight: 0,
          fontFamily: "system-ui",
        }}
      >
      {/* left rail: defs + palette + run items */}
      <div
        style={{
          width: 230,
          flexShrink: 0,
          overflowY: "auto",
          display: "flex",
          flexDirection: "column",
          gap: 10,
        }}
      >
        <Panel title="Workflows" count={defs.length}>
          <Button
            onClick={newDef}
            disabled={!editable}
            size="md"
            title={editable ? "Create a new workflow definition and open it in the editor." : "Administrator access is required to create workflows."}
          >
            + New
          </Button>
          <div style={{ marginTop: 6 }}>
            {defs.map((d) => (
              <div
                key={d.name}
                onClick={() => openDef(d.name)}
                title="Open this workflow definition for editing."
                style={{
                  ...row,
                  fontWeight: graph?.name === d.name ? 600 : 400,
                }}
              >
                <span>{d.name}</span>
                <Badge
                  label={d.valid ? "ok" : "bad"}
                  variant={d.valid ? "success" : "error"}
                />
              </div>
            ))}
          </div>
        </Panel>
        <Panel title="Blocks" count={blocks.length}>
          <Button
            onClick={newBlock}
            disabled={!editable}
            size="md"
            title={editable ? "Create a new custom delegate block." : "Administrator access is required to create custom blocks."}
          >
            + New
          </Button>
          {!editable && (
            <div style={{ fontSize: 11, color: "var(--sg-text-faint)", lineHeight: 1.4, marginTop: 6 }}>
              Administrator access is required to save workflows or custom blocks. You can still inspect and validate definitions.
            </div>
          )}
          <div style={{ marginTop: 6 }}>
            {blocks.map((b) => (
              <div
                key={b.name}
                onClick={() => addNode(b)}
                title={`produces ${b.produces} — click to add to the canvas`}
                style={row}
              >
                <span>{b.name}</span>
                <span style={{ display: "flex", gap: 4, alignItems: "center" }}>
                  {editable && b.custom && b.executor === "delegate" && (
                    <Button
                      size="sm"
                      onClick={(e) => {
                        e.stopPropagation();
                        editExistingBlock(b);
                      }}
                      style={{ padding: "0 6px" }}
                      title="edit this custom block"
                    >
                      ✎
                    </Button>
                  )}
                  <Badge
                    label={b.custom ? "custom" : b.produces}
                    variant={b.custom ? "info" : "neutral"}
                  />
                </span>
              </div>
            ))}
          </div>
        </Panel>
        {editBlock && (
          <Panel title={editBlock.isNew ? "New custom block" : `Edit block: ${editBlock.name}`}>
            <div style={{ display: "grid", gap: 6 }}>
              <label style={lbl} title="Identifier for this custom block (letters, digits, - _ .); fixed once created.">
                name
                <input
                  style={{ ...inp, width: "100%" }}
                  value={editBlock.name}
                  disabled={!editBlock.isNew}
                  onChange={(e) => setEditBlock({ ...editBlock, name: e.target.value })}
                />
              </label>
              <label style={lbl} title="Artifact type this block takes as input.">
                consumes
                <select
                  style={{ ...inp, width: "100%" }}
                  value={editBlock.consumes}
                  onChange={(e) => setEditBlock({ ...editBlock, consumes: e.target.value })}
                >
                  {ARTIFACT_TYPES.map((a) => (
                    <option key={a} value={a}>
                      {a}
                    </option>
                  ))}
                </select>
              </label>
              <label style={lbl} title="Artifact type this block emits (branch, or none).">
                produces
                <select
                  style={{ ...inp, width: "100%" }}
                  value={editBlock.produces}
                  onChange={(e) => setEditBlock({ ...editBlock, produces: e.target.value })}
                >
                  <option value="branch">branch</option>
                  <option value="none">none</option>
                </select>
              </label>
              <label style={lbl} title="Persona the delegate runs as when this block executes.">
                persona
                <input
                  style={{ ...inp, width: "100%" }}
                  list="wf-persona-opts"
                  value={editBlock.persona}
                  onChange={(e) => setEditBlock({ ...editBlock, persona: e.target.value })}
                />
              </label>
              <label style={lbl} title="Instructions given to the delegate each time this block runs.">
                prompt
                <textarea
                  style={{ ...inp, width: "100%", minHeight: 80, fontFamily: "ui-monospace, monospace" }}
                  value={editBlock.prompt}
                  onChange={(e) => setEditBlock({ ...editBlock, prompt: e.target.value })}
                />
              </label>
              <div style={{ display: "flex", gap: 6, alignItems: "center" }}>
                <Button onClick={saveBlock} disabled={!editable} size="md" title="Save this custom block definition.">
                  Save
                </Button>
                <Button
                  variant="danger"
                  size="md"
                  onClick={deleteBlock}
                  disabled={!editable && !editBlock.isNew}
                  title={editBlock.isNew ? "Discard this new block." : "Delete this custom block."}
                >
                  {editBlock.isNew ? "Cancel" : "Delete"}
                </Button>
                {blockStatus && <span style={{ fontSize: 12, color: "var(--sg-danger-dark)" }}>{blockStatus}</span>}
              </div>
            </div>
          </Panel>
        )}
      </div>

      {/* center: canvas. minWidth:0 lets this flex item shrink below the 1600px
          SVG canvas's intrinsic width (the canvas scrolls inside its overflow
          box); without it the center refused to shrink and squeezed the side
          rails to zero width — the page looked like just the canvas + buttons. */}
      <div style={{ flex: 1, minWidth: 0, display: "flex", flexDirection: "column" }}>
        <div
          style={{
            display: "flex",
            alignItems: "center",
            gap: 8,
            marginBottom: 6,
          }}
        >
          <strong>{graph ? graph.name : "no workflow open"}</strong>
          {version && (
            <Badge label={`v ${version.slice(0, 8)}`} variant="neutral" />
          )}
          <Button onClick={validate} disabled={!graph} size="md" title="Check the current workflow for errors without saving.">
            Validate
          </Button>
          <Button
            variant="primary"
            size="md"
            onClick={save}
            disabled={!graph || !editable}
            title={editable ? "Save the workflow definition (fails if the on-disk version changed)." : "Administrator access is required to save workflows."}
          >
            Save
          </Button>
          <InlineStatus status={status} />
          <Spinner loading={loading} text="loading…" />
        </div>
        <div
          style={{
            flex: 1,
            border: "1px solid var(--sg-border-medium)",
            borderRadius: 6,
            overflow: "auto",
            background: "var(--sg-surface-alt)",
          }}
          onClick={() => setSelected(null)}
        >
          <svg width={canvasW} height={canvasH} style={{ display: "block" }}>
            <defs>
              <marker
                id="arrow"
                markerWidth="8"
                markerHeight="8"
                refX="7"
                refY="3"
                orient="auto"
              >
                <path d="M0,0 L7,3 L0,6 Z" fill="var(--sg-text-faint)" />
              </marker>
            </defs>
            {graph?.nodes.map((n) =>
              (["next", "on_pass", "on_fail"] as const).map((edge) => {
                const t = n[edge];
                if (!t || !pos[t]) return null;
                const a = center(n.id),
                  b = center(t);
                const color =
                  edge === "on_pass"
                    ? "var(--sg-success-dark)"
                    : edge === "on_fail"
                      ? "var(--sg-danger)"
                      : "var(--sg-text-faint)";
                return (
                  <line
                    key={`${n.id}-${edge}`}
                    x1={a.x}
                    y1={a.y}
                    x2={b.x}
                    y2={b.y}
                    stroke={color}
                    strokeWidth={1.5}
                    markerEnd="url(#arrow)"
                    strokeDasharray={edge === "next" ? undefined : "5,3"}
                  />
                );
              }),
            )}
            {graph?.nodes.flatMap((n) =>
              n.in.map((b) => {
                if (!pos[b.producer]) return null;
                const a = center(b.producer),
                  c = center(n.id);
                return (
                  <line
                    key={`${n.id}-in-${b.input}`}
                    x1={a.x}
                    y1={a.y}
                    x2={c.x}
                    y2={c.y}
                    stroke="var(--sg-text-pale)"
                    strokeWidth={1}
                    strokeDasharray="2,3"
                  />
                );
              }),
            )}
            {graph?.nodes.map((n) => {
              const p = pos[n.id] || { x: 0, y: 0 };
              const isSel = n.id === selected;
              const child = n.block === FOREACH_BLOCK ? childWorkflowName(n) : "";
              const isCallout = n.block === FOREACH_BLOCK;
              return (
                <g
                  key={n.id}
                  transform={`translate(${p.x},${p.y})`}
                  style={{ cursor: "grab" }}
                  onMouseDown={(e) => onNodeDown(n.id, e)}
                  onClick={(e) => e.stopPropagation()}
                >
                  {/* a callout renders as a stacked card: the child workflow behind it */}
                  {isCallout && (
                    <rect
                      x={4}
                      y={-4}
                      width={NODE_W}
                      height={NODE_H}
                      rx={6}
                      fill="var(--sg-info-bg)"
                      stroke="var(--sg-info-border)"
                      strokeWidth={1}
                    />
                  )}
                  <rect
                    width={NODE_W}
                    height={NODE_H}
                    rx={6}
                    fill={isCallout ? "var(--sg-info-bg)" : "var(--sg-surface)"}
                    stroke={isSel ? "var(--sg-info)" : isCallout ? "var(--sg-purple)" : "var(--sg-border-medium)"}
                    strokeWidth={isSel ? 2 : 1}
                    strokeDasharray={isCallout ? "6,3" : undefined}
                  />
                  <text x={8} y={20} fontSize={13} fontWeight={600} fill="var(--sg-text)">
                    {nodeTitle(n)}
                  </text>
                  <text x={8} y={38} fontSize={11} fill={isCallout ? "var(--sg-purple)" : "var(--sg-text-faint)"}>
                    {isCallout ? `↳ workflow: ${child || "(unset)"}` : n.block}
                    {n.custom ? " ⚙" : ""}
                  </text>
                  {isCallout && child ? (
                    <text
                      x={8}
                      y={50}
                      fontSize={10}
                      fill="var(--sg-purple)"
                      style={{ cursor: "pointer", textDecoration: "underline" }}
                      onClick={(e) => {
                        e.stopPropagation();
                        openDef(child);
                      }}
                    >
                      open {child} ↗
                    </text>
                  ) : (
                    <text x={8} y={50} fontSize={10} fill="var(--sg-text-pale)">
                      {participantSummary(n) || `→ ${n.produces}`}
                    </text>
                  )}
                  {n.id === graph?.start && (
                    <circle cx={NODE_W - 10} cy={10} r={4} fill="var(--sg-success-dark)" />
                  )}
                </g>
              );
            })}
          </svg>
        </div>
      </div>

      {/* right: inspector */}
      <div style={{ width: 270, flexShrink: 0, overflowY: "auto" }}>
        <Panel title={sel ? `Node · ${sel.id}` : "Inspector"}>
          {!sel && (
            <div style={{ color: "var(--sg-text-faint)", fontSize: 13 }}>
              Select a node, or click a block to add one.
            </div>
          )}
          {sel && graph && (
            <NodeInspector
              key={`${graph.name}:${sel.id}`}
              node={sel}
              graph={graph}
              mutate={mutate}
              onDelete={() => deleteNode(sel.id)}
              workflows={defs.map((d) => d.name)}
              onOpenWorkflow={openDef}
            />
          )}
        </Panel>
      </div>

      </div>
    </div>
  );
}


