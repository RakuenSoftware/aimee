import { useMemo, useState } from "react";
import { Button } from "@rakuensoftware/smoothgui";
import type { Message } from "../../ir/session";
import { renderMd } from "../chat/markdown";
import {
  getJSON,
  inp,
  postJSON,
  type Draft,
  type WorkspaceOption,
} from "./types";


export function Composer({
  draft,
  defs,
  workspaces,
  update,
  onSubmit,
  submitting,
  submitMsg,
}: {
  draft: Draft;
  defs: string[];
  workspaces: WorkspaceOption[];
  update: (patch: Partial<Draft>) => void;
  onSubmit: () => void;
  submitting: boolean;
  submitMsg: string;
}) {
  // Always include the draft's stored workflow as an option, even if it isn't in the
  // fetched defs (a stale/renamed def), so the select never renders blank.
  const base = defs.length ? defs : ["build"];
  const workflows = base.includes(draft.workflow) ? base : [draft.workflow, ...base];

  // "Draft with a delegate": one tool-free LLM completion (server-side
  // /api/proposal/draft) turns the title + notes into proposal markdown, shown as a
  // PREVIEW the user explicitly accepts — so it never silently clobbers their notes.
  const [drafting, setDrafting] = useState(false);
  const [preview, setPreview] = useState<string | null>(null);
  const previewHtml = useMemo(() => (preview !== null ? renderMd(preview) : ""), [preview]);
  const [draftErr, setDraftErr] = useState("");
  const busy = drafting || submitting;

  // "Load a proposal from the project": a read-only, path-confined browser over
  // the server's local checkout. Picking a .md file previews its contents into the
  // same accept-first preview panel used by the delegate draft, so it never
  // silently clobbers the body.
  const [browsing, setBrowsing] = useState(false);
  const [browsePath, setBrowsePath] = useState("");
  const [entries, setEntries] = useState<{ name: string; type: "dir" | "file" }[]>([]);
  const [browseErr, setBrowseErr] = useState("");
  const [browseLoading, setBrowseLoading] = useState(false);

  const loadTree = async (path: string) => {
    setBrowseErr("");
    setBrowseLoading(true);
    try {
      const d = await getJSON<{ path: string; entries: { name: string; type: "dir" | "file" }[] }>(
        `/api/workflow/repo/tree?path=${encodeURIComponent(path)}`,
      );
      setBrowsePath(d.path || "");
      // Directories first, then files; each group alphabetical.
      const es = (d.entries || []).slice().sort((a, b) =>
        a.type !== b.type ? (a.type === "dir" ? -1 : 1) : a.name.localeCompare(b.name),
      );
      setEntries(es);
    } catch (e) {
      setBrowseErr(`could not list: ${(e as Error).message}`);
      setEntries([]);
    } finally {
      setBrowseLoading(false);
    }
  };
  const openBrowser = () => {
    setBrowsing(true);
    void loadTree(browsePath || "docs/proposals");
  };
  const parentPath = (p: string) => {
    const i = p.lastIndexOf("/");
    return i > 0 ? p.slice(0, i) : "";
  };
  const pickFile = async (name: string) => {
    const rel = browsePath ? `${browsePath}/${name}` : name;
    setBrowseErr("");
    setBrowseLoading(true);
    try {
      const d = await getJSON<{ content: string; truncated: boolean }>(
        `/api/workflow/repo/file?path=${encodeURIComponent(rel)}`,
      );
      setPreview(d.content || "");
      setBrowsing(false);
    } catch (e) {
      setBrowseErr(`could not read: ${(e as Error).message}`);
    } finally {
      setBrowseLoading(false);
    }
  };

  const generate = async () => {
    if (drafting) return; // re-entrancy guard (the button is also disabled while busy)
    setDraftErr("");
    setPreview(null);
    const title = draft.title.trim();
    const body = draft.body.trim();
    if (!title && !body) {
      setDraftErr("Add a title or some notes first.");
      return;
    }
    // Title + notes are the SUBJECT; the server system prompt frames them as data.
    const message: Message = { role: "user", blocks: [{ type: "text", text:
      `Title: ${title || "(untitled)"}\n\nNotes / requirements:\n${body || "(none)"}` }] };
    setDrafting(true);
    try {
      const { status: st, data } = await postJSON<{ text?: string; error?: string }>(
        "/api/proposal/draft",
        { message },
      );
      if (st >= 200 && st < 300 && data.text) setPreview(data.text);
      else setDraftErr(data.error || `draft failed (HTTP ${st})`);
    } catch {
      setDraftErr("draft failed");
    } finally {
      setDrafting(false);
    }
  };

  return (
    <div style={{ maxWidth: 820 }}>
      <strong style={{ fontSize: 18 }}>New proposal</strong>
      <div style={{ fontSize: 12, color: "var(--sg-text-faint)", margin: "4px 0 12px" }}>
        Describe the change; aimee runs the chosen workflow end-to-end and parks at human
        gates. Draft is saved locally on this device (cleared on logout).
      </div>
      <div style={{ display: "grid", gridTemplateColumns: "2fr 1fr", gap: 10 }}>
        <L label="Title">
          <input
            value={draft.title}
            onChange={(e) => update({ title: e.target.value })}
            placeholder="Short proposal title (becomes the H1)"
            style={inp}
            disabled={busy}
          />
        </L>
        <L label="Workflow">
          <select
            value={draft.workflow}
            onChange={(e) => update({ workflow: e.target.value })}
            style={inp}
            disabled={busy}
            title="Workflow to run this proposal through end-to-end."
          >
            {workflows.map((w) => (
              <option key={w} value={w}>
                {w}
              </option>
            ))}
          </select>
        </L>
      </div>
      {workspaces.length > 0 && (
        <L label="Managed repository">
          <select
            aria-label="Proposal repository"
            value={workspaces.some((workspace) => workspace.value === draft.repo) ? draft.repo : "__custom__"}
            onChange={(e) => update({ repo: e.target.value === "__custom__" ? "" : e.target.value })}
            style={inp}
            disabled={busy}
            title="Repository checkout the workflow is allowed to modify."
          >
            <option value="__custom__">Custom server path…</option>
            {workspaces.map((workspace) => <option key={workspace.value} value={workspace.value}>{workspace.label}</option>)}
          </select>
        </L>
      )}
      {(!workspaces.some((workspace) => workspace.value === draft.repo) || workspaces.length === 0) && (
        <L label="Repository checkout (required)">
          <input
            aria-label="Repository checkout (required)"
            value={draft.repo}
            onChange={(e) => update({ repo: e.target.value })}
            placeholder="/srv/repos/my-project"
            style={inp}
            disabled={busy}
            title="Absolute checkout path visible to the Aimee server."
          />
        </L>
      )}
      <L label="Proposal (Markdown)">
        <textarea
          value={draft.body}
          onChange={(e) => update({ body: e.target.value })}
          rows={18}
          style={{ ...inp, fontFamily: "monospace", fontSize: 13, lineHeight: 1.5 }}
          disabled={busy}
        />
      </L>

      {preview !== null && (
        <div
          style={{
            border: "1px solid var(--sg-info-border)",
            background: "var(--sg-surface-alt)",
            borderRadius: 6,
            padding: 10,
            marginTop: 10,
          }}
        >
          <div style={{ display: "flex", alignItems: "center", gap: 8, marginBottom: 6 }}>
            <strong style={{ fontSize: 13 }}>Delegate draft — preview</strong>
            <Button
              variant="primary"
              size="md"
              onClick={() => {
                update({ body: preview });
                setPreview(null);
              }}
              title="Replace the proposal body with this generated draft."
            >
              Use this draft
            </Button>
            <Button onClick={() => setPreview(null)} size="md" title="Discard this draft preview and keep your current body.">
              Discard
            </Button>
            <span style={{ fontSize: 11, color: "var(--sg-text-faint)" }}>Replaces the body above.</span>
          </div>
          <div
            style={{ fontSize: 13, lineHeight: 1.5, maxHeight: 320, overflow: "auto" }}
            dangerouslySetInnerHTML={{ __html: previewHtml }}
          />
        </div>
      )}

      <div style={{ display: "flex", alignItems: "center", gap: 10, marginTop: 10 }}>
        <Button
          variant="primary"
          size="md"
          onClick={onSubmit}
          disabled={busy}
          title="Submit the proposal and start the selected workflow."
        >
          {submitting ? "Submitting…" : `Submit → run "${draft.workflow || "build"}"`}
        </Button>
        <Button
          size="md"
          onClick={() => void generate()}
          disabled={busy}
          title="Generate a proposal draft from your title and notes (shown as a preview to accept)."
        >
          {drafting ? "Drafting…" : "✨ Draft with a delegate"}
        </Button>
        <Button
          size="md"
          onClick={() => (browsing ? setBrowsing(false) : openBrowser())}
          disabled={busy}
          title="Browse the project checkout and load a .md file as the proposal."
        >
          {browsing ? "Close browser" : "📂 Load from project"}
        </Button>
        {submitMsg && <span style={{ fontSize: 12, color: "var(--sg-danger-dark)" }}>{submitMsg}</span>}
        {draftErr && <span style={{ fontSize: 12, color: "var(--sg-danger-dark)" }}>{draftErr}</span>}
      </div>

      {browsing && (
        <div
          style={{
            border: "1px solid var(--sg-info-border)",
            background: "var(--sg-surface-alt)",
            borderRadius: 6,
            padding: 10,
            marginTop: 10,
          }}
        >
          <div style={{ display: "flex", alignItems: "center", gap: 8, marginBottom: 6 }}>
            <strong style={{ fontSize: 13 }}>Project</strong>
            <span style={{ fontSize: 12, color: "var(--sg-text-secondary)", fontFamily: "monospace", overflowWrap: "anywhere" }}>
              /{browsePath}
            </span>
            {browseLoading && <span style={{ fontSize: 11, color: "var(--sg-text-pale)" }}>loading…</span>}
            <span style={{ marginLeft: "auto", fontSize: 11, color: "var(--sg-text-faint)" }}>
              Pick a .md file to load it as the proposal.
            </span>
          </div>
          {browseErr && <div style={{ fontSize: 12, color: "var(--sg-danger-dark)", marginBottom: 6 }}>{browseErr}</div>}
          <div style={{ maxHeight: 280, overflow: "auto", border: "1px solid var(--sg-surface-sunken)", borderRadius: 4 }}>
            {browsePath && (
              <BrowseRow icon="↩" label=".." onClick={() => void loadTree(parentPath(browsePath))} />
            )}
            {entries.length === 0 && !browseLoading && (
              <div style={{ padding: "8px 10px", color: "var(--sg-text-hint)", fontSize: 13 }}>
                No sub-folders or .md files here.
              </div>
            )}
            {entries.map((e) =>
              e.type === "dir" ? (
                <BrowseRow
                  key={e.name}
                  icon="📁"
                  label={e.name}
                  onClick={() => void loadTree(browsePath ? `${browsePath}/${e.name}` : e.name)}
                />
              ) : (
                <BrowseRow key={e.name} icon="📄" label={e.name} onClick={() => void pickFile(e.name)} />
              ),
            )}
          </div>
        </div>
      )}
    </div>
  );
}

function BrowseRow({ icon, label, onClick }: { icon: string; label: string; onClick: () => void }) {
  return (
    <div
      onClick={onClick}
      style={{
        display: "flex",
        alignItems: "center",
        gap: 8,
        padding: "6px 10px",
        cursor: "pointer",
        borderBottom: "1px solid var(--sg-surface-alt)",
        fontSize: 13,
      }}
      onMouseEnter={(ev) => (ev.currentTarget.style.background = "var(--sg-info-bg)")}
      onMouseLeave={(ev) => (ev.currentTarget.style.background = "transparent")}
    >
      <span style={{ width: 16, textAlign: "center" }}>{icon}</span>
      <span style={{ overflowWrap: "anywhere" }}>{label}</span>
    </div>
  );
}

function L({ label, children }: { label: string; children: React.ReactNode }) {
  return (
    <label style={{ display: "block", marginTop: 8 }}>
      <span style={{ color: "var(--sg-text-faint)", fontSize: 12, display: "block", marginBottom: 2 }}>
        {label}
      </span>
      {children}
    </label>
  );
}
