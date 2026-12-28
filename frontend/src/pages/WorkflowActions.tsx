import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import { Panel, Badge, Spinner, InlineStatus, EmptyState, Button } from "@rakuensoftware/smoothgui";
import { isAbortError } from "../api/client";
import { useVisibilityInterval } from "../hooks/useVisibilityInterval";
import { renderMd } from "./chat/markdown";
import {
  DRAFT_KEY,
  POLL_MS,
  emptyDraft,
  getJSON,
  isHumanGatePause,
  isTerminal,
  loadDraft,
  postJSON,
  proposalDraftError,
  sendAction,
  statusOf,
  type Draft,
  type Item,
  type Trigger,
  type TriggerRegistryResponse,
  type WfEvent,
  type WorkspaceOption,
} from "./workflow-actions/types";
import {
  Composer,
  RunPolicyPanel,
  StatusHeader,
  Timeline,
  TriggersPanel,
  triggerRulesPayload,
  triggerValidationError,
} from "./workflow-actions/Panels";

export { isHumanGatePause, isTerminal, proposalDraftError, triggerRulesPayload, triggerValidationError, TriggersPanel };
export type { Draft, Trigger };

export default function WorkflowActions() {
  const [items, setItems] = useState<Item[]>([]);
  const [showAll, setShowAll] = useState(false);
  const [selId, setSelId] = useState<string | null>(null);
  const [detail, setDetail] = useState<Item | null>(null);
  const [events, setEvents] = useState<WfEvent[]>([]);
  const [proposalMd, setProposalMd] = useState<string>("");
  const proposalHtml = useMemo(() => (proposalMd ? renderMd(proposalMd) : ""), [proposalMd]);
  const [proposalTrunc, setProposalTrunc] = useState(false);
  const [loading, setLoading] = useState(false);
  const [status, setStatus] = useState<{ kind: "ok" | "err"; msg: string } | null>(null);
  const [gateMsg, setGateMsg] = useState("");
  const [composing, setComposing] = useState(false);
  const [draft, setDraft] = useState<Draft>(loadDraft);
  const [defs, setDefs] = useState<string[]>([]);
  const [triggers, setTriggers] = useState<Trigger[]>([]);
  const [triggerVersion, setTriggerVersion] = useState("");
  const [triggerEditable, setTriggerEditable] = useState(false);
  const [workflowOperator, setWorkflowOperator] = useState(false);
  const [triggerMaxRules, setTriggerMaxRules] = useState(32);
  const [triggerRegistryError, setTriggerRegistryError] = useState("");
  const [triggerLoadError, setTriggerLoadError] = useState("");
  const [triggerWorkspaces, setTriggerWorkspaces] = useState<WorkspaceOption[]>([]);
  const [triggersOpen, setTriggersOpen] = useState(true);
  const [submitMsg, setSubmitMsg] = useState("");
  const [submitting, setSubmitting] = useState(false);
  const afterRef = useRef(0); // events pagination cursor for the open proposal
  const reqRef = useRef(0); // monotonic open token: stale async loads (older selection) no-op
  const openAbortRef = useRef<AbortController | null>(null);
  const listReqRef = useRef(0);
  const listAbortRef = useRef<AbortController | null>(null);

  const refreshList = useCallback(() => {
    listAbortRef.current?.abort();
    const controller = new AbortController();
    listAbortRef.current = controller;
    const reqId = ++listReqRef.current;
    getJSON<{ items: Item[] }>(showAll ? "/api/workflow/items/all" : "/api/workflow/items", {
      signal: controller.signal,
    })
      .then((d) => {
        if (!controller.signal.aborted && reqId === listReqRef.current) setItems(d.items || []);
      })
      .catch((e) => {
        if (controller.signal.aborted || isAbortError(e)) return;
        if (reqId === listReqRef.current)
          setStatus({ kind: "err", msg: showAll ? `list all failed: ${e.message}` : "list failed" });
      });
  }, [showAll]);

  useEffect(() => {
    refreshList();
    return () => {
      listAbortRef.current?.abort();
    };
  }, [refreshList]);

  useEffect(() => {
    const controller = new AbortController();
    const opts = { signal: controller.signal };
    // Workflow choices for the composer's picker (falls back to "build").
    getJSON<{ defs: { name: string; valid?: boolean }[] }>("/api/workflow/defs", opts)
      .then((d) => { if (!controller.signal.aborted) setDefs((d.defs || []).filter((x) => x.valid !== false).map((x) => x.name)); })
      .catch((e) => { if (!controller.signal.aborted && !isAbortError(e)) setDefs([]); });
    // Configured trigger rules — what auto-starts runs and whether this caller
    // may edit the global registry.
    getJSON<TriggerRegistryResponse>("/api/workflow/triggers", opts)
      .then((d) => {
        if (controller.signal.aborted) return;
        setTriggers(d.triggers || []);
        setTriggerVersion(d.version || "");
        setTriggerEditable(d.editable === true);
        setWorkflowOperator(d.operator === true);
        setTriggerMaxRules(d.max_rules || 32);
        setTriggerRegistryError(d.registry_error || "");
        setTriggerLoadError("");
      })
      .catch((e: Error) => {
        if (controller.signal.aborted || isAbortError(e)) return;
        setTriggers([]);
        setTriggerEditable(false);
        setWorkflowOperator(false);
        setTriggerLoadError(`Could not load triggers: ${e.message}`);
      });
    // Offer managed repositories by name. A custom server-visible path remains
    // available for repositories outside the managed workspace root.
    getJSON<{ root?: string; projects?: string[] }>("/api/git/projects", opts)
      .then((d) => {
        if (controller.signal.aborted) return;
        const root = (d.root || "").replace(/\/+$/, "");
        const byPath = new Map<string, string>();
        for (const name of d.projects || []) {
          if (root && name) byPath.set(`${root}/${name}`, name);
        }
        setTriggerWorkspaces([...byPath].map(([value, label]) => ({ value, label })));
      })
      .catch((e) => { if (!controller.signal.aborted && !isAbortError(e)) setTriggerWorkspaces([]); });
    return () => { controller.abort(); };
  }, []);

  // Persist the in-progress draft locally (device-local; cleared on logout).
  useEffect(() => {
    const id = window.setTimeout(() => {
      try {
        localStorage.setItem(DRAFT_KEY, JSON.stringify(draft));
      } catch {
        /* quota/full — drafting still works in-memory */
      }
    }, 300);
    return () => window.clearTimeout(id);
  }, [draft]);

  const startNew = useCallback(() => {
    setComposing(true);
    setSelId(null);
    setDetail(null);
    setSubmitMsg("");
    setDraft((current) => ({
      ...current,
      repo: current.repo || (triggerWorkspaces.length === 1 ? triggerWorkspaces[0].value : ""),
    }));
  }, [triggerWorkspaces]);
  const updateDraft = useCallback(
    (patch: Partial<Draft>) => setDraft((d) => ({ ...d, ...patch })),
    [],
  );

  // Load a proposal's full detail: the item row, its source markdown, and the head
  // of its event timeline (resetting the pagination cursor).
  const openProposal = useCallback((id: string) => {
    openAbortRef.current?.abort();
    const controller = new AbortController();
    openAbortRef.current = controller;
    const opts = { signal: controller.signal };
    const myReq = ++reqRef.current; // invalidates any still-in-flight prior load
    const live = () => !controller.signal.aborted && myReq === reqRef.current;
    setComposing(false);
    setSelId(id);
    setLoading(true);
    setEvents([]);
    afterRef.current = 0;
    setGateMsg("");
    Promise.all([
      getJSON<Item>(`/api/workflow/items/${encodeURIComponent(id)}`, opts)
        .then((d) => live() && setDetail(d))
        .catch(() => live() && setDetail(null)),
      getJSON<{ proposal_md: string; truncated: boolean }>(
        `/api/workflow/items/${encodeURIComponent(id)}/proposal`,
        opts,
      )
        .then((d) => {
          if (!live()) return;
          setProposalMd(d.proposal_md || "");
          setProposalTrunc(!!d.truncated);
        })
        .catch(() => {
          if (!live()) return;
          setProposalMd("");
          setProposalTrunc(false);
        }),
      getJSON<{ events: WfEvent[]; next_after: number }>(
        `/api/workflow/items/${encodeURIComponent(id)}/events?limit=200`,
        opts,
      )
        .then((d) => {
          if (!live()) return;
          setEvents(d.events || []);
          afterRef.current = d.next_after || 0;
        })
        .catch(() => {}),
    ]).finally(() => {
      if (live()) setLoading(false);
    });
  }, []);

  // Submit the composed proposal for autonomous execution. proposal_md is the H1
  // title + body; on success the draft is cleared and we open the new run's detail.
  const submitProposal = useCallback(async () => {
    const title = draft.title.trim();
    const body = draft.body.trim();
    const validation = proposalDraftError(draft);
    if (validation) {
      setSubmitMsg(validation);
      return;
    }
    const repo = draft.repo.trim();
    const md = title ? `# ${title}\n\n${body}` : body;
    setSubmitting(true);
    setSubmitMsg("");
    try {
      const { status: st, data } = await postJSON<{ work_item_id?: string; error?: string }>(
        "/api/dev/submit",
        { proposal_md: md, workflow: draft.workflow || "build", repo },
      );
      if (st >= 200 && st < 300 && data.work_item_id) {
        try {
          localStorage.removeItem(DRAFT_KEY);
        } catch {
          /* ignore */
        }
        setDraft(emptyDraft());
        setComposing(false);
        refreshList();
        openProposal(data.work_item_id); // flow straight into watching it run
      } else {
        setSubmitMsg(data.error || `submit failed (HTTP ${st})`);
      }
    } catch {
      setSubmitMsg("submit failed");
    } finally {
      setSubmitting(false);
    }
  }, [draft, refreshList, openProposal]);

  // Poll the open proposal while it's active and visible: refresh the row and
  // append only new events (after=cursor, so no re-fetch/dup). Stops automatically
  // once the item reaches a terminal state or the tab is backgrounded.
  const pollActiveSel = selId && (!detail || !isTerminal(detail.state)) ? selId : null;
  const selIdRef = useRef<string | null>(selId);
  const pollInFlightRef = useRef(false);
  const pollAbortRef = useRef<AbortController | null>(null);
  const mountedRef = useRef(true);
  useEffect(() => {
    selIdRef.current = selId;
    pollAbortRef.current?.abort();
  }, [selId]);
  useEffect(() => {
    mountedRef.current = true;
    return () => {
      mountedRef.current = false;
      openAbortRef.current?.abort();
      pollAbortRef.current?.abort();
    };
  }, []);
  useVisibilityInterval(() => {
    const id = pollActiveSel;
    if (!id || pollInFlightRef.current) return;
    pollInFlightRef.current = true;
    pollAbortRef.current?.abort();
    const controller = new AbortController();
    pollAbortRef.current = controller;
    const opts = { signal: controller.signal };
    void (async () => {
      try {
        const [it, d] = await Promise.all([
          getJSON<Item>(`/api/workflow/items/${encodeURIComponent(id)}`, opts),
          getJSON<{ events: WfEvent[]; next_after: number }>(
            `/api/workflow/items/${encodeURIComponent(id)}/events?after=${afterRef.current}&limit=200`,
            opts,
          ),
        ]);
        if (controller.signal.aborted || !mountedRef.current || selIdRef.current !== id) return;
        setDetail(it);
        setItems((prev) => prev.map((p) => (p.id === it.id ? it : p)));
        if (d.events && d.events.length) {
          // Idempotent append: keep only events past the last one we hold, so no
          // race (re-open, overlapping tick) can duplicate a row.
          setEvents((prev) => {
            const lastId = prev.length ? prev[prev.length - 1].id : 0;
            const fresh = d.events.filter((e) => e.id > lastId);
            return fresh.length ? [...prev, ...fresh] : prev;
          });
          afterRef.current = d.next_after || afterRef.current;
        }
      } catch {
        /* transient; next tick retries */
      } finally {
        if (pollAbortRef.current === controller) pollAbortRef.current = null;
        pollInFlightRef.current = false;
      }
    })();
  }, pollActiveSel ? POLL_MS : null);

  const decideGate = useCallback(
    async (decision: "approve" | "reject") => {
      if (!selId) return;
      setGateMsg("");
      try {
        const { status: st, data } = await postJSON<{ error?: string }>(
          `/api/workflow/items/${encodeURIComponent(selId)}/gate`,
          { decision },
        );
        if (!mountedRef.current) return;
        if (st >= 200 && st < 300) {
          setGateMsg(decision === "approve" ? "Approved — resuming." : "Rejected.");
          openProposal(selId); // refresh detail + events after the decision
        } else {
          setGateMsg(data.error || `failed (HTTP ${st})`);
        }
      } catch {
        if (mountedRef.current) setGateMsg("gate decision failed");
      }
    },
    [selId, openProposal],
  );

  // Lifecycle control (pause / resume / stop / delete). On success we refresh the
  // open proposal (or clear the selection after a delete).
  const [actMsg, setActMsg] = useState("");
  const [acting, setActing] = useState(false);
  const doLifecycle = useCallback(
    async (action: "pause" | "resume" | "stop" | "delete") => {
      if (!selId || acting) return;
      if (action === "stop" && !window.confirm("Stop this run? It will be abandoned and cannot be resumed."))
        return;
      if (action === "delete" && !window.confirm("Delete this run permanently? Its history and proposal file will be removed."))
        return;
      setActMsg("");
      setActing(true);
      try {
        const isDel = action === "delete";
        const { status: st, data } = await sendAction<{ error?: string }>(
          isDel
            ? `/api/workflow/items/${encodeURIComponent(selId)}`
            : `/api/workflow/items/${encodeURIComponent(selId)}/${action}`,
          isDel ? "DELETE" : "POST",
        );
        if (st >= 200 && st < 300) {
          if (isDel) {
            setSelId(null);
            setDetail(null);
            refreshList();
          } else {
            openProposal(selId); // refresh detail + events after the transition
          }
        } else {
          setActMsg(data.error || `failed (HTTP ${st})`);
        }
      } catch {
        setActMsg("action failed");
      } finally {
        setActing(false);
      }
    },
    [selId, acting, refreshList, openProposal],
  );

  const canDecide = workflowOperator && !!detail && isHumanGatePause(detail.pause_reason);
  // Which lifecycle controls apply to the current item.
  const term = !!detail && isTerminal(detail.state);
  const paused = !!detail && !term && !!detail.pause_reason;
  const canPause = !!detail && !term && !detail.pause_reason;
  const canResume = paused && !isHumanGatePause(detail!.pause_reason);
  const canStop = !!detail && !term;

  return (
    <div style={{ display: "flex", height: "100%", fontFamily: "system-ui" }}>
      {/* left rail: proposal list */}
      <div
        style={{
          width: 300,
          flexShrink: 0,
          borderRight: "1px solid var(--sg-border-light)",
          overflowY: "auto",
          padding: 12,
        }}
      >
        <div style={{ display: "flex", alignItems: "center", gap: 8, marginBottom: 8 }}>
          <strong style={{ fontSize: 16 }}>Workflows</strong>
          <Badge label={`${items.length}`} variant="neutral" />
          <Button onClick={refreshList} size="md" title="Reload the proposal list.">
            Refresh
          </Button>
        </div>
        <Button
          variant="primary"
          size="md"
          onClick={startNew}
          title="Start composing a new proposal to submit."
          style={{
            width: "100%",
            marginBottom: 8,
            ...(composing ? { background: "var(--sg-info-bg)", color: "var(--sg-info)" } : {}),
          }}
        >
          + New proposal
        </Button>
        {workflowOperator && (
          <label
            style={{ fontSize: 12, color: "var(--sg-text-secondary)", display: "flex", alignItems: "center", gap: 6 }}
            title="Show every run across all users, not just your own."
          >
            <input type="checkbox" checked={showAll} onChange={(e) => setShowAll(e.target.checked)} />
            Show all (operator)
          </label>
        )}
        {status && (
          <div style={{ marginTop: 6 }}>
            <InlineStatus status={status} />
          </div>
        )}
        <TriggersPanel
          triggers={triggers}
          onChange={setTriggers}
          version={triggerVersion}
          onVersion={setTriggerVersion}
          workflows={defs}
          workspaces={triggerWorkspaces}
          editable={triggerEditable}
          maxRules={triggerMaxRules}
          registryError={triggerRegistryError}
          loadError={triggerLoadError}
          open={triggersOpen}
          onToggle={() => setTriggersOpen((v) => !v)}
        />
        <RunPolicyPanel editable={workflowOperator} />
        <div style={{ marginTop: 8 }}>
          {items.length === 0 && (
            <EmptyState message="No proposals yet." inline />
          )}
          {items.map((it) => {
            const s = statusOf(it);
            return (
              <div
                key={it.id}
                onClick={() => openProposal(it.id)}
                title="Open this run to see its status and history."
                style={{
                  padding: "8px 8px",
                  borderRadius: 6,
                  cursor: "pointer",
                  marginBottom: 4,
                  background: selId === it.id ? "var(--sg-info-bg)" : "transparent",
                  border: "1px solid",
                  borderColor: selId === it.id ? "var(--sg-info-border)" : "var(--sg-surface-active)",
                }}
              >
                <div style={{ display: "flex", justifyContent: "space-between", gap: 6 }}>
                  <span style={{ fontWeight: 600, fontSize: 13, wordBreak: "break-all" }}>
                    {it.proposal_name || it.id}
                  </span>
                </div>
                <div style={{ display: "flex", alignItems: "center", gap: 6, marginTop: 4 }}>
                  <Badge label={s.label} variant={s.variant} />
                  <span style={{ fontSize: 11, color: "var(--sg-text-hint)" }}>{it.workflow}</span>
                </div>
              </div>
            );
          })}
        </div>
      </div>

      {/* main: composer (new proposal) OR selected proposal detail */}
      <div style={{ flex: 1, minWidth: 0, overflowY: "auto", padding: 16 }}>
        {composing && (
          <Composer
            draft={draft}
            defs={defs}
            workspaces={triggerWorkspaces}
            update={updateDraft}
            onSubmit={() => void submitProposal()}
            submitting={submitting}
            submitMsg={submitMsg}
          />
        )}
        {!composing && !detail && (
          <div style={{ color: "var(--sg-text-faint)", fontSize: 14, marginTop: 20 }}>
            Select a proposal to see its status and history, or start a new one.
            <Spinner loading={loading} text="loading…" />
          </div>
        )}
        {!composing && detail && (
          <>
            <div style={{ display: "flex", alignItems: "center", gap: 10, marginBottom: 4 }}>
              <strong style={{ fontSize: 18 }}>{detail.proposal_name || detail.id}</strong>
              <Badge label={statusOf(detail).label} variant={statusOf(detail).variant} />
              <Spinner loading={loading} text="" />
            </div>
            <StatusHeader item={detail} />

            {/* Lifecycle controls: start (resume) / pause / stop / delete. Shown by
                the item's current state; a run at a human gate uses Approve/Reject
                (below) rather than resume. */}
            <div style={{ display: "flex", alignItems: "center", gap: 8, flexWrap: "wrap", margin: "4px 0 10px" }}>
              {canResume && (
                <Button onClick={() => void doLifecycle("resume")} disabled={acting} size="md" title="Resume this paused run.">
                  ▶ Start
                </Button>
              )}
              {canPause && (
                <Button onClick={() => void doLifecycle("pause")} disabled={acting} size="md" title="Pause this active run.">
                  ⏸ Pause
                </Button>
              )}
              {canStop && (
                <Button
                  variant="danger"
                  size="md"
                  onClick={() => void doLifecycle("stop")}
                  disabled={acting}
                  title="Abandon this run; it cannot be resumed."
                >
                  ⏹ Stop
                </Button>
              )}
              <Button
                variant="danger"
                size="md"
                onClick={() => void doLifecycle("delete")}
                disabled={acting}
                style={{ marginLeft: "auto" }}
                title="Permanently delete this run, its history, and proposal file."
              >
                🗑 Delete
              </Button>
              {actMsg && <span style={{ fontSize: 12, color: "var(--sg-danger-dark)", flexBasis: "100%" }}>{actMsg}</span>}
            </div>

            {canDecide && (
              <Panel title={`Human gate · ${detail.stage}`}>
                <div style={{ display: "flex", alignItems: "center", gap: 8 }}>
                  <Button onClick={() => void decideGate("approve")} size="md" title="Approve this gate and resume the run.">
                    Approve
                  </Button>
                  <Button
                    variant="danger"
                    size="md"
                    onClick={() => void decideGate("reject")}
                    title="Reject at this gate."
                  >
                    Reject
                  </Button>
                  {gateMsg && <span style={{ fontSize: 12, color: "var(--sg-text-secondary)" }}>{gateMsg}</span>}
                </div>
              </Panel>
            )}

            <Panel title={`History · ${events.length} events`}>
              <Timeline events={events} />
            </Panel>

            <Panel title="Proposal">
              {proposalTrunc && (
                <div style={{ fontSize: 12, color: "var(--sg-warning-dark)", marginBottom: 6 }}>
                  ⚠ Proposal truncated (over the size cap); showing the first part.
                </div>
              )}
              {proposalMd ? (
                <div
                  style={{ fontSize: 13, lineHeight: 1.5, overflowWrap: "anywhere" }}
                  dangerouslySetInnerHTML={{ __html: proposalHtml }}
                />
              ) : (
                <EmptyState message="No proposal markdown." inline />
              )}
            </Panel>
          </>
        )}
      </div>
    </div>
  );
}
