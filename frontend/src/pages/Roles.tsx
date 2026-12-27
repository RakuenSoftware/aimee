import { useCallback, useEffect, useRef, useState } from "react";
import { Button, Panel, InlineStatus } from "@rakuensoftware/smoothgui";
import { apiGetJson as getJSON, apiSendJson as sendJSON } from "../api/client";
import { isValidIdentifier } from "../shared/format";
import { fieldLabel as lbl, fieldTextarea as ta } from "../shared/formStyles";

/* Roles page: edit the shared ROLE vocabulary — each role's name, what it does
 * (the delegate system-prompt template), and its per-role turn cap (max_turns,
 * -1 = infinite, the default). Roles are the routing key personas and agents are
 * matched on. Split out of the Personas tab so the turn cap reads as a role
 * setting, never a persona one — personas never carry a turn limit. */

const nameOk = (s: string) => isValidIdentifier(s);

/* Upsert `max_turns` into a role template's YAML frontmatter so the dedicated
 * field and the raw body stay consistent on save. -1 = infinite. */
function withMaxTurns(body: string, mt: number): string {
  const fm = /^---\r?\n([\s\S]*?)\r?\n---\r?\n?/;
  const m = body.match(fm);
  if (m) {
    let inner = m[1];
    inner = /^max_turns:.*$/m.test(inner)
      ? inner.replace(/^max_turns:.*$/m, `max_turns: ${mt}`)
      : `max_turns: ${mt}\n${inner}`;
    return body.replace(fm, `---\n${inner}\n---\n\n`);
  }
  return `---\nmax_turns: ${mt}\n---\n\n${body}`;
}

type Status = { kind: "ok" | "err"; msg: string } | null;

export default function Roles() {
  const [status, setStatus] = useState<Status>(null);
  const [roles, setRoles] = useState<string[]>([]);
  const [roleSel, setRoleSel] = useState<string | null>(null);
  const [roleBody, setRoleBody] = useState("");
  const [roleMaxTurns, setRoleMaxTurns] = useState<number>(-1); // -1 = infinite
  const mountedRef = useRef(true);
  const openReqRef = useRef(0);

  useEffect(() => {
    mountedRef.current = true;
    return () => {
      mountedRef.current = false;
      ++openReqRef.current;
    };
  }, []);

  const refreshRoles = useCallback(() => {
    getJSON<{ role_templates?: string[] }>("/api/roles")
      .then((d) => { if (mountedRef.current) setRoles((d.role_templates || []).slice().sort()); })
      .catch(() => { if (mountedRef.current) setRoles([]); });
  }, []);

  const openRole = useCallback((name: string) => {
    const reqId = ++openReqRef.current;
    setRoleSel(name);
    setRoleBody("");
    setRoleMaxTurns(-1);
    getJSON<{ content?: string; max_turns?: number }>(`/api/roles/${encodeURIComponent(name)}`)
      .then((d) => {
        if (!mountedRef.current || reqId !== openReqRef.current) return;
        setRoleBody(d.content || "");
        setRoleMaxTurns(typeof d.max_turns === "number" ? d.max_turns : -1);
      })
      .catch(() => {
        if (mountedRef.current && reqId === openReqRef.current) setRoleBody("");
      });
  }, []);

  const saveRole = async () => {
    if (!roleSel) return;
    try {
      const { status: st } = await sendJSON("PUT", `/api/roles/${encodeURIComponent(roleSel)}`, {
        content: withMaxTurns(roleBody, roleMaxTurns),
      });
      if (st >= 200 && st < 300) {
        setStatus({ kind: "ok", msg: `role “${roleSel}” saved` });
        refreshRoles();
      } else setStatus({ kind: "err", msg: `save failed (${st})` });
    } catch {
      setStatus({ kind: "err", msg: "save failed" });
    }
  };

  const newRole = () => {
    const name = window.prompt("New role name (letters, digits, - or _):")?.trim();
    if (!name) return;
    if (!nameOk(name)) {
      setStatus({ kind: "err", msg: "invalid role name" });
      return;
    }
    setRoleSel(name);
    setRoleBody(`You are a ${name} delegate. Your mission is to …\n`);
    setRoleMaxTurns(-1);
  };

  const deleteRole = async () => {
    if (!roleSel) return;
    if (!window.confirm(`Delete role “${roleSel}”? (built-ins reset to default)`)) return;
    try {
      const { status: st } = await sendJSON("DELETE", `/api/roles/${encodeURIComponent(roleSel)}`);
      if (st >= 200 && st < 300) {
        setStatus({ kind: "ok", msg: `role “${roleSel}” deleted` });
        setRoleSel(null);
        setRoleBody("");
        refreshRoles();
      } else setStatus({ kind: "err", msg: `delete failed (${st})` });
    } catch {
      setStatus({ kind: "err", msg: "delete failed" });
    }
  };

  useEffect(() => {
    refreshRoles();
  }, [refreshRoles]);

  return (
    <div style={{ padding: 16, fontFamily: "system-ui", height: "100%", overflow: "auto" }}>
      <div style={{ display: "flex", alignItems: "center", gap: 10, marginBottom: 12 }}>
        <strong style={{ fontSize: 18 }}>Roles</strong>
        <InlineStatus status={status} />
      </div>

      <div style={{ maxWidth: 720 }}>
        <Panel title="Roles" count={roles.length}>
          <p style={{ fontSize: 12, color: "var(--sg-text-secondary)", margin: "0 0 8px" }}>
            The shared vocabulary. A role’s body describes what it does; personas and agents are matched on
            these names (plus the <code>all</code> wildcard). The turn cap is a <strong>role</strong> setting —
            personas never carry one.
          </p>
          <div style={{ display: "flex", flexWrap: "wrap", gap: 6, marginBottom: 8 }}>
            {roles.map((r) => (
              <Button
                key={r}
                size="md"
                onClick={() => openRole(r)}
                style={{ background: roleSel === r ? "var(--sg-info-bg)" : "var(--sg-surface)" }}
                title="Open this role to edit its prompt template and turn cap."
              >
                {r}
              </Button>
            ))}
            <Button size="md" onClick={newRole} style={{ borderStyle: "dashed" }} title="Create a new role, prompting for its name.">
              + New
            </Button>
          </div>
          {roleSel && (
            <div>
              <label style={lbl}>
                {roleSel} — what it does (delegate system-prompt template)
              </label>
              <textarea rows={12} style={ta} value={roleBody} onChange={(e) => setRoleBody(e.target.value)} />
              <label style={{ ...lbl, marginTop: 8 }}>
                Max turns per delegate run (−1 = infinite, the default)
              </label>
              <input
                type="number"
                min={-1}
                step={1}
                style={{ ...ta, height: "auto" }}
                value={roleMaxTurns}
                onChange={(e) => {
                  const v = parseInt(e.target.value, 10);
                  setRoleMaxTurns(Number.isFinite(v) ? v : -1);
                }}
              />
              <div style={{ display: "flex", gap: 8, marginTop: 8 }}>
                <Button size="md" onClick={saveRole} title="Save this role's template and turn cap.">
                  Save role
                </Button>
                <Button variant="danger" size="md" onClick={deleteRole} title="Delete this role; built-in roles reset to their default.">
                  Delete
                </Button>
              </div>
            </div>
          )}
        </Panel>
      </div>
    </div>
  );
}
