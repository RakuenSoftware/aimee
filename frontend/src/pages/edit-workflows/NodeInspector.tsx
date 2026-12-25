import { useEffect, useState } from "react";
import { Panel, KeyValue, Button } from "@rakuensoftware/smoothgui";
import {
  FOREACH_BLOCK,
  IMPLEMENT_BLOCK,
  ROUNDTABLE_BLOCK,
  childWorkflowName,
  readParticipants,
  readTddTest,
  type Binding,
  type GNode,
  type GraphDef,
  type ModelInfo,
  type Participant,
  type PersonaInfo,
} from "./GraphHelpers";

export function NodeInspector({
  node,
  graph,
  mutate,
  onDelete,
  personas,
  agents,
  workflows,
  onOpenWorkflow,
}: {
  node: GNode;
  graph: GraphDef;
  mutate: (fn: (g: GraphDef) => GraphDef) => void;
  onDelete: () => void;
  personas: PersonaInfo[];
  agents: ModelInfo[];
  workflows: string[];
  onOpenWorkflow: (name: string) => void;
}) {
  // A roundtable runs a panel of lenses (several persona+delegate participants);
  // every other action runs a single persona on a single delegate.
  const isMulti = node.block === ROUNDTABLE_BLOCK;
  // implement steps can opt into TDD: a second (test-author) agent writes the
  // failing tests before the implementer makes them pass.
  const isImplement = node.block === IMPLEMENT_BLOCK;

  const [title, setTitle] = useState("");
  const [task, setTask] = useState("");
  const [parts, setParts] = useState<Participant[]>([]);
  const [quorum, setQuorum] = useState(0);
  const [focus, setFocus] = useState("");
  const [tdd, setTdd] = useState(false);
  const [testPart, setTestPart] = useState<Participant>({
    persona: "",
    delegate: "",
  });
  const [showAdv, setShowAdv] = useState(false);
  const [paramsText, setParamsText] = useState("");
  const [paramsErr, setParamsErr] = useState("");

  // Re-hydrate the structured fields from the node whenever the selection changes.
  useEffect(() => {
    const p = (node.params || {}) as Record<string, unknown>;
    setTitle(typeof p.title === "string" ? p.title : "");
    setTask(typeof p.task === "string" ? p.task : "");
    let ps = readParticipants(node);
    if (isMulti) {
      while (ps.length < 2) ps = [...ps, { persona: "", delegate: "" }];
    } else {
      ps = ps.length ? [ps[0]] : [{ persona: "", delegate: "" }];
    }
    setParts(ps);
    setQuorum(typeof p.quorum === "number" ? p.quorum : 0);
    setFocus(typeof p.focus === "string" ? p.focus : "");
    setTdd(p.tdd === true || p.tdd === "true");
    setTestPart(readTddTest(node));
    setParamsText(node.params ? JSON.stringify(node.params, null, 2) : "");
    setParamsErr("");
    setShowAdv(false);
  }, [node.id]); // eslint-disable-line react-hooks/exhaustive-deps

  // Serialize the structured fields back into the node's params, preserving any
  // params the form doesn't manage (e.g. freeze base_branch, gate.human policy).
  //   roundtable -> panel.required = personas and panel.pins contains only
  //                 explicit positive persona->agent requirements.
  //   single     -> persona + delegate (forward params; honored once the
  //                 author/implement executors read them)
  const commitStep = (next: {
    title?: string;
    task?: string;
    parts?: Participant[];
    quorum?: number;
    focus?: string;
    tdd?: boolean;
    testPart?: Participant;
  }) => {
    const t = next.title ?? title;
    const tk = next.task ?? task;
    const pr = next.parts ?? parts;
    const q = next.quorum ?? quorum;
    const fc = next.focus ?? focus;
    const td = next.tdd ?? tdd;
    const tp = next.testPart ?? testPart;
    if (next.title !== undefined) setTitle(next.title);
    if (next.task !== undefined) setTask(next.task);
    if (next.parts !== undefined) setParts(next.parts);
    if (next.quorum !== undefined) setQuorum(next.quorum);
    if (next.focus !== undefined) setFocus(next.focus);
    if (next.tdd !== undefined) setTdd(next.tdd);
    if (next.testPart !== undefined) setTestPart(next.testPart);
    mutate((g) => {
      const n = g.nodes.find((x) => x.id === node.id);
      if (!n) return g;
      const params: Record<string, unknown> = { ...(n.params || {}) };
      if (t.trim()) params.title = t;
      else delete params.title;
      if (tk.trim()) params.task = tk;
      else delete params.task;
      const cleaned = pr
        .map((x) => ({ persona: x.persona.trim(), delegate: x.delegate.trim() }))
        .filter((x) => x.persona || x.delegate);
      if (isMulti) {
        delete params.persona;
        delete params.delegate;
        delete params.participants;
        const panel: Record<string, unknown> = {
          ...((params.panel as Record<string, unknown>) || {}),
        };
        const lenses = cleaned.map((x) => x.persona).filter(Boolean);
        if (lenses.length) panel.required = lenses;
        else delete panel.required;
        delete panel.personas;
        const pins = Object.fromEntries(
          cleaned
            .filter((x) => x.persona && x.delegate)
            .map((x) => [x.persona, x.delegate]),
        );
        if (Object.keys(pins).length) panel.pins = pins;
        else delete panel.pins;
        if (Object.keys(panel).length) params.panel = panel;
        else delete params.panel;
        if (q > 0) params.quorum = q;
        else delete params.quorum;
        // review lens: the acceptance/plan gates set this so the panel judges the
        // work AGAINST the ask (completion, quality, missing tests).
        if (fc.trim()) params.focus = fc;
        else delete params.focus;
      } else {
        delete params.panel;
        delete params.quorum;
        delete params.participants;
        const one = cleaned[0];
        if (one?.persona) params.persona = one.persona;
        else delete params.persona;
        if (one?.delegate) params.delegate = one.delegate;
        else delete params.delegate;
        // implement TDD: a second (test-author) agent + the tdd flag. The
        // implementer reuses persona/delegate above; the test author is
        // test_persona/test_delegate. All cleared when TDD is off or unset.
        if (isImplement && td) {
          params.tdd = true;
          const tperson = tp.persona.trim();
          const tdeleg = tp.delegate.trim();
          if (tperson) params.test_persona = tperson;
          else delete params.test_persona;
          if (tdeleg) params.test_delegate = tdeleg;
          else delete params.test_delegate;
        } else {
          delete params.tdd;
          delete params.test_persona;
          delete params.test_delegate;
        }
      }
      n.params = Object.keys(params).length ? params : undefined;
      return g;
    });
  };

  const setPart = (i: number, field: keyof Participant, v: string) =>
    commitStep({
      parts: parts.map((p, idx) => (idx === i ? { ...p, [field]: v } : p)),
    });
  const addPart = () =>
    commitStep({ parts: [...parts, { persona: "", delegate: "" }] });
  const delPart = (i: number) =>
    commitStep({ parts: parts.filter((_, idx) => idx !== i) });

  const setEdge = (edge: "next" | "on_pass" | "on_fail", v: string) =>
    mutate((g) => {
      const n = g.nodes.find((x) => x.id === node.id);
      if (n) n[edge] = v || undefined;
      return g;
    });
  const setStart = () =>
    mutate((g) => {
      g.start = node.id;
      return g;
    });
  const others = graph.nodes.filter((n) => n.id !== node.id);

  const commitParams = (text: string) => {
    setParamsText(text);
    if (!text.trim()) {
      setParamsErr("");
      mutate((g) => {
        const n = g.nodes.find((x) => x.id === node.id);
        if (n) n.params = undefined;
        return g;
      });
      return;
    }
    try {
      const obj = JSON.parse(text) as Record<string, unknown>;
      setParamsErr("");
      mutate((g) => {
        const n = g.nodes.find((x) => x.id === node.id);
        if (n) n.params = obj;
        return g;
      });
    } catch {
      setParamsErr("invalid JSON");
    }
  };

  const addBinding = () =>
    mutate((g) => {
      const n = g.nodes.find((x) => x.id === node.id);
      if (n)
        n.in.push({
          input: "src",
          producer: others[0]?.id || "",
          output: "out",
        });
      return g;
    });
  const setBinding = (i: number, field: keyof Binding, v: string) =>
    mutate((g) => {
      const n = g.nodes.find((x) => x.id === node.id);
      if (n) n.in[i] = { ...n.in[i], [field]: v };
      return g;
    });
  const delBinding = (i: number) =>
    mutate((g) => {
      const n = g.nodes.find((x) => x.id === node.id);
      if (n) n.in.splice(i, 1);
      return g;
    });

  return (
    <div style={{ fontSize: 13 }}>
      <label style={lbl}>Step title</label>
      <input
        value={title}
        placeholder={node.id}
        onChange={(e) => commitStep({ title: e.target.value })}
        style={{ ...inp, width: "100%" }}
      />

      <label style={{ ...lbl, marginTop: 8 }}>What this step should do</label>
      <textarea
        value={task}
        placeholder="Describe the task for this step…"
        onChange={(e) => commitStep({ task: e.target.value })}
        rows={4}
        style={{ ...inp, width: "100%" }}
      />

      <label style={{ ...lbl, marginTop: 8 }}>
        {isMulti
          ? "Panel — personas & delegates"
          : isImplement && tdd
            ? "Implementation — persona & delegate"
            : "Persona & delegate"}
      </label>
      {parts.map((p, i) => (
        <div key={i} style={{ display: "flex", gap: 4, marginBottom: 4 }}>
          <input
            list="wf-persona-opts"
            value={p.persona}
            placeholder="persona"
            title="Persona this step's agent runs as."
            onChange={(e) => setPart(i, "persona", e.target.value)}
            style={{ ...inp, flex: 1, minWidth: 0 }}
          />
          <input
            list="wf-delegate-opts"
            value={p.delegate}
            placeholder="specific agent (optional)"
            title="Optional positive pin: require this specific agent. Blank allows any enabled, role-eligible delegate."
            onChange={(e) => setPart(i, "delegate", e.target.value)}
            style={{ ...inp, flex: 1, minWidth: 0 }}
          />
          {(isMulti || parts.length > 1) && (
            <Button onClick={() => delPart(i)} size="sm" title="remove">
              ×
            </Button>
          )}
        </div>
      ))}
      {isMulti && (
        <div style={{ display: "flex", alignItems: "center", gap: 10 }}>
          <Button onClick={addPart} size="sm" title="Add another persona/delegate to the review panel.">
            + participant
          </Button>
          <label style={{ ...lbl, margin: 0 }} title="How many panelists must pass; blank means all.">
            quorum&nbsp;
            <input
              type="number"
              min={0}
              value={quorum || ""}
              placeholder="all"
              onChange={(e) =>
                commitStep({ quorum: Number(e.target.value) || 0 })
              }
              style={{ ...inp, width: 56 }}
            />
          </label>
        </div>
      )}
      {isMulti && (
        <>
          <label style={{ ...lbl, marginTop: 8 }}>
            Review focus (what the panel judges the work against)
          </label>
          <textarea
            value={focus}
            placeholder="e.g. does this plan satisfy the proposal? / was the proposal completed — quality, missing tests?"
            onChange={(e) => commitStep({ focus: e.target.value })}
            rows={2}
            style={{ ...inp, width: "100%" }}
          />
        </>
      )}
      {isImplement && (
        <div style={{ marginTop: 8 }}>
          <label
            style={{
              ...lbl,
              display: "flex",
              alignItems: "center",
              gap: 6,
              cursor: "pointer",
              margin: "4px 0",
            }}
          >
            <input
              type="checkbox"
              checked={tdd}
              onChange={(e) => commitStep({ tdd: e.target.checked })}
            />
            TDD — a second agent writes the failing tests, then the implementer
            makes them pass
          </label>
          {tdd && (
            <>
              <label style={{ ...lbl, marginTop: 6 }}>
                Test author — persona & delegate
              </label>
              <div style={{ display: "flex", gap: 4, marginBottom: 4 }}>
                <input
                  list="wf-persona-opts"
                  value={testPart.persona}
                  placeholder="persona"
                  onChange={(e) =>
                    commitStep({
                      testPart: { ...testPart, persona: e.target.value },
                    })
                  }
                  style={{ ...inp, flex: 1, minWidth: 0 }}
                />
                <input
                  list="wf-delegate-opts"
                  value={testPart.delegate}
                  placeholder="delegate"
                  onChange={(e) =>
                    commitStep({
                      testPart: { ...testPart, delegate: e.target.value },
                    })
                  }
                  style={{ ...inp, flex: 1, minWidth: 0 }}
                />
              </div>
            </>
          )}
        </div>
      )}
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

      {node.block === FOREACH_BLOCK && (
        <div style={{ margin: "8px 0" }}>
          <label style={lbl}>child workflow (each packet runs it)</label>
          <div style={{ display: "flex", gap: 6, alignItems: "center" }}>
            <select
              value={childWorkflowName(node)}
              title="Workflow each fan-out packet runs."
              onChange={(e) => {
                const v = e.target.value;
                mutate((g) => ({
                  ...g,
                  nodes: g.nodes.map((n) =>
                    n.id === node.id
                      ? { ...n, params: { ...(n.params || {}), workflow: v } }
                      : n,
                  ),
                }));
              }}
              style={{ ...inp, flex: 1 }}
            >
              <option value="">— pick a workflow —</option>
              {workflows
                .filter((w) => w !== graph.name)
                .map((w) => (
                  <option key={w} value={w}>
                    {w}
                  </option>
                ))}
            </select>
            <Button
              size="sm"
              onClick={() => onOpenWorkflow(childWorkflowName(node))}
              disabled={!childWorkflowName(node)}
              title="open the child workflow in this editor"
            >
              open ↗
            </Button>
          </div>
        </div>
      )}

      <div style={{ borderTop: "1px solid var(--sg-border-light)", margin: "10px 0 6px" }} />
      <KeyValue label="block" value={node.block + (node.custom ? " (custom)" : "")} mono />
      <KeyValue label="produces" value={node.produces} mono />
      <div style={{ margin: "6px 0" }}>
        <Button
          size="md"
          onClick={setStart}
          disabled={graph.start === node.id}
          title="Make this node the workflow's start node."
        >
          {graph.start === node.id ? "start node ✓" : "set as start"}
        </Button>
      </div>

      <label style={lbl} title="Named outputs from other nodes fed into this step.">Inputs</label>
      {node.in.map((b, i) => (
        <div key={i} style={{ display: "flex", gap: 4, marginBottom: 4 }}>
          <input
            value={b.input}
            title="Name this step refers to the input by."
            onChange={(e) => setBinding(i, "input", e.target.value)}
            style={{ ...inp, width: 60 }}
          />
          <select
            value={b.producer}
            title="Which upstream node supplies this input."
            onChange={(e) => setBinding(i, "producer", e.target.value)}
            style={inp}
          >
            <option value="">—</option>
            {others.map((o) => (
              <option key={o.id} value={o.id}>
                {o.id}
              </option>
            ))}
          </select>
          <Button onClick={() => delBinding(i)} size="sm" title="Remove this input binding.">
            ×
          </Button>
        </div>
      ))}
      <Button onClick={addBinding} size="sm" title="Add an input binding from another node's output.">
        + input
      </Button>

      {(["next", "on_pass", "on_fail"] as const).map((edge) => (
        <div key={edge} style={{ marginTop: 6 }}>
          <label style={lbl}>{edge}</label>
          <select
            value={node[edge] || ""}
            title="Node to go to on this transition."
            onChange={(e) => setEdge(edge, e.target.value)}
            style={{ ...inp, width: "100%" }}
          >
            <option value="">—</option>
            {others.map((o) => (
              <option key={o.id} value={o.id}>
                {o.id}
              </option>
            ))}
          </select>
        </div>
      ))}

      <div style={{ marginTop: 10 }}>
        <Button
          size="sm"
          onClick={() => {
            const nv = !showAdv;
            setShowAdv(nv);
            if (nv) {
              setParamsText(node.params ? JSON.stringify(node.params, null, 2) : "");
              setParamsErr("");
            }
          }}
          title="Show/hide the raw params JSON editor."
        >
          {showAdv ? "▾ Advanced (raw params)" : "▸ Advanced (raw params)"}
        </Button>
      </div>
      {showAdv && (
        <>
          <label style={{ ...lbl, marginTop: 6 }}>params (JSON)</label>
          <textarea
            value={paramsText}
            onChange={(e) => commitParams(e.target.value)}
            rows={6}
            style={{
              ...inp,
              width: "100%",
              fontFamily: "monospace",
              fontSize: 12,
            }}
          />
          {paramsErr && (
            <div style={{ color: "var(--sg-danger-dark)", fontSize: 12 }}>{paramsErr}</div>
          )}
          <div style={{ color: "var(--sg-text-hint)", fontSize: 11, marginTop: 2 }}>
            Editing raw params? Reselect the step to refresh the fields above.
          </div>
        </>
      )}

      <Button
        variant="danger"
        size="md"
        onClick={onDelete}
        style={{ marginTop: 10 }}
        title="Remove this node from the workflow."
      >
        Delete node
      </Button>
    </div>
  );
}

/* ---- inline styles ---- */
export const row: React.CSSProperties = {
  display: "flex",
  justifyContent: "space-between",
  alignItems: "center",
  padding: "4px 2px",
  cursor: "pointer",
  fontSize: 13,
};
export const lbl: React.CSSProperties = {
  display: "block",
  color: "var(--sg-text-faint)",
  fontSize: 12,
  margin: "4px 0 2px",
};
export const inp: React.CSSProperties = {
  fontSize: 13,
  padding: "3px 5px",
  border: "1px solid var(--sg-border-medium)",
  borderRadius: 4,
};
