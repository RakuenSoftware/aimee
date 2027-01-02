/* Connections and credentials live here; model configuration lives on Models. */
import { useCallback, useEffect, useState } from "react";
import { Panel, Badge, Spinner, Modal, InlineStatus, EmptyState, Button } from "@rakuensoftware/smoothgui";
import { providerRequest, type ProviderConnection } from "../providers/api";
import OAuthFlow, { type OAuthVendor } from "../providers/OAuthFlow";

const inputStyle: React.CSSProperties = { width: "100%", boxSizing: "border-box", padding: "6px 8px", marginTop: 4 };
const protocols = ["openai", "anthropic", "gemini", "mistral", "ollama", "llama_native", "claude-oauth", "chatgpt-oauth", "gemini-oauth", "vibe-oauth"];
const CODEX_DEFAULT_ENDPOINT = "https://chatgpt.com/backend-api/codex";

function oauthVendorFor(provider: string, auth: string): { vendor: OAuthVendor; label: string; defaultName: string } | null {
  if (auth === "claude-oauth" || provider === "claude-oauth" || provider === "claude" || provider === "claude-code") {
    return { vendor: "claude", label: "Claude", defaultName: "claude" };
  }
  if (auth === "codex-oauth" || provider === "chatgpt-oauth" || provider === "chatgpt") {
    return { vendor: "codex", label: "Codex", defaultName: "codex" };
  }
  if (auth === "gemini-oauth" || provider === "gemini-oauth") {
    return { vendor: "gemini", label: "Gemini", defaultName: "gemini" };
  }
  if (auth === "vibe-oauth" || provider === "vibe-oauth") {
    return { vendor: "vibe", label: "Mistral Vibe", defaultName: "vibe" };
  }
  return null;
}

function initialProviderType(connection: ProviderConnection | null): string {
  if (!connection) return "openai";
  if (connection.provider === "claude" || connection.provider === "claude-code" || connection.auth_type === "claude-oauth") return "claude-oauth";
  if (connection.provider === "chatgpt" || connection.auth_type === "codex-oauth") return "chatgpt-oauth";
  if (connection.provider === "gemini" && connection.auth_type === "gemini-oauth") return "gemini-oauth";
  if (connection.provider === "mistral" && connection.auth_type === "vibe-oauth") return "vibe-oauth";
  return connection.provider;
}

function ProviderEditor({ connection, onClose, onSaved }: {
  connection: ProviderConnection | null;
  onClose: () => void;
  onSaved: () => void;
}) {
  const [name, setName] = useState(connection?.name || "");
  const [provider, setProvider] = useState(initialProviderType(connection));
  const [endpoint, setEndpoint] = useState(connection?.endpoint || "");
  const [auth, setAuth] = useState(connection?.auth_type || "bearer");
  const [nativeCodex, setNativeCodex] = useState(connection?.backend === "provider-cli" && connection?.cli_kind === "codex");
  const [key, setKey] = useState("");
  const [busy, setBusy] = useState(false);
  const [oauthBusy, setOauthBusy] = useState(false);
  const [error, setError] = useState("");

  const oauthInfo = oauthVendorFor(provider, auth);
  const isOAuth = oauthInfo !== null;
  const effectiveProvider =
    provider === "claude-oauth" ? "claude"
      : provider === "chatgpt-oauth" ? "chatgpt"
        : provider === "gemini-oauth" ? "gemini"
          : provider === "vibe-oauth" ? "mistral"
            : provider;
  const modalBusy = busy || oauthBusy;

  const selectProviderType = (next: string) => {
    setProvider(next);
    setNativeCodex(false);
    setKey("");
    setError("");
    if (next === "anthropic") {
      setAuth("x-api-key");
    } else if (next === "claude-oauth") {
      setAuth("claude-oauth");
      if (!connection) { setEndpoint(""); if (!name.trim()) setName("claude"); }
    } else if (next === "chatgpt-oauth") {
      setAuth("codex-oauth");
      if (!connection) { setEndpoint(CODEX_DEFAULT_ENDPOINT); if (!name.trim()) setName("codex"); }
    } else if (next === "gemini-oauth") {
      setAuth("gemini-oauth");
      if (!connection) { setEndpoint(""); if (!name.trim()) setName("gemini"); }
    } else if (next === "vibe-oauth") {
      setAuth("vibe-oauth");
      if (!connection) { setEndpoint(""); if (!name.trim()) setName("vibe"); }
    } else {
      setAuth("bearer");
    }
  };

  const buildSavePayload = (saveName: string, create: boolean) => {
    const resolvedEndpoint =
      effectiveProvider === "chatgpt" && auth === "codex-oauth" && !endpoint.trim()
        ? CODEX_DEFAULT_ENDPOINT
        : endpoint.trim();
    const isGeminiOAuth = effectiveProvider === "gemini" && auth === "gemini-oauth";
    const isVibeOAuth = effectiveProvider === "mistral" && auth === "vibe-oauth";
    return {
      name: saveName,
      provider: effectiveProvider,
      endpoint: isGeminiOAuth || isVibeOAuth || effectiveProvider === "claude" ? "" : resolvedEndpoint,
      auth_type: auth,
      create,
      ...(!isOAuth && key.trim() ? { api_key: key.trim() } : {}),
      ...(effectiveProvider === "chatgpt" ? {
        backend: nativeCodex ? "provider-cli" : "http",
        ...(nativeCodex ? { cli_kind: "codex", cli_cmd: connection?.cli_cmd || "codex", session_reuse: connection?.session_reuse ?? true } : {}),
      } : isGeminiOAuth ? {
        backend: "provider-cli",
        cli_kind: "gemini",
        cli_cmd: connection?.cli_cmd && connection.cli_cmd !== "gemini" ? connection.cli_cmd : "agy",
        session_reuse: connection?.session_reuse ?? true,
      } : isVibeOAuth ? {
        backend: "provider-cli",
        cli_kind: "vibe",
        cli_cmd: connection?.cli_cmd || "vibe",
        session_reuse: connection?.session_reuse ?? true,
      } : connection?.provider === "chatgpt" && effectiveProvider !== connection.provider ? { backend: "http" } : {}),
    };
  };

  const save = async (event: React.FormEvent) => {
    event.preventDefault();
    setBusy(true);
    setError("");
    try {
      await providerRequest("/api/providers/save", buildSavePayload(name.trim(), !connection));
      onSaved();
    } catch (err) {
      setError(err instanceof Error ? err.message : "Could not save provider");
    } finally { setBusy(false); }
  };

  const handleOAuthAuthenticated = useCallback(async (agent: string) => {
    if (connection) {
      // Editing an existing OAuth connection: credentials are refreshed in Vault.
      return;
    }
    const desiredName = name.trim() || oauthInfo?.defaultName || agent;
    // The OAuth poll already registered the default vendor connection (agent).
    // Save explicitly if the operator picked a custom name or Codex CLI execution.
    if (desiredName !== agent || (effectiveProvider === "chatgpt" && nativeCodex)) {
      setBusy(true);
      setError("");
      try {
        await providerRequest("/api/providers/save", buildSavePayload(desiredName, desiredName !== agent));
      } catch (err) {
        setError(err instanceof Error ? err.message : "Signed in, but could not save provider settings");
        setBusy(false);
        return;
      } finally {
        setBusy(false);
      }
    }
    onSaved();
  }, [connection, name, oauthInfo, effectiveProvider, nativeCodex, endpoint, auth, onSaved]);

  return (
    <Modal open title={connection ? "Edit provider" : "Add provider"} onClose={() => { if (!modalBusy) onClose(); }} size="md">
      <form onSubmit={save}>
        <div style={{ display: "grid", gap: 12 }}>
          <label>Provider name
            <input style={inputStyle} value={name} onChange={e => setName(e.target.value)} required={!isOAuth} maxLength={63}
              disabled={modalBusy || !!connection} placeholder={oauthInfo ? oauthInfo.defaultName : "e.g. work-openai"} autoFocus={!connection} />
          </label>
          <label>Provider type
            <select style={inputStyle} value={provider} disabled={modalBusy || !!connection?.model_count}
              onChange={e => selectProviderType(e.target.value)}>
              {[...new Set([...protocols, provider])].map(p => <option key={p} value={p}>{p}</option>)}
            </select>
          </label>
          {effectiveProvider === "chatgpt" && <label>Execution
            <select style={inputStyle} value={nativeCodex ? "codex" : "http"} disabled={modalBusy}
              onChange={e => setNativeCodex(e.target.value === "codex")}>
              <option value="http">Direct model API</option>
              <option value="codex">Codex agent</option>
            </select>
          </label>}
          {!isOAuth && <>
            <label>Endpoint
              <input style={inputStyle} value={endpoint} onChange={e => setEndpoint(e.target.value)} disabled={modalBusy}
                placeholder="https://api.example.com/v1" required />
            </label>
            <label>Authentication
              <select style={inputStyle} value={auth} onChange={e => setAuth(e.target.value)} disabled={modalBusy}>
                {[...new Set(["bearer", "x-api-key", "none", ...(effectiveProvider === "gemini" ? ["gemini-oauth"] : []), ...(effectiveProvider === "mistral" ? ["vibe-oauth"] : []), auth])].map(a => <option key={a} value={a}>{a}</option>)}
              </select>
            </label>
            {auth !== "none" && <label>{connection ? "API key (leave blank to keep current)" : "API key"}
              <input style={inputStyle} type="password" autoComplete="new-password" value={key}
                onChange={e => setKey(e.target.value)} disabled={modalBusy} />
            </label>}
          </>}
          {isOAuth && oauthInfo && (
            <OAuthFlow
              vendor={oauthInfo.vendor}
              label={oauthInfo.label}
              reauthenticate={!!connection}
              disabled={busy}
              onAuthenticated={handleOAuthAuthenticated}
              onBusyChange={setOauthBusy}
            />
          )}
        </div>
        {connection && <p>Connection changes apply to its attached models.</p>}
        {error && <InlineStatus status={{ kind: "err", msg: error }} />}
        <div style={{ display: "flex", gap: 8, marginTop: 16 }}>
          {(!isOAuth || !!connection) && (
            <Button type="submit" disabled={modalBusy}>{busy ? "Saving…" : "Save provider"}</Button>
          )}
          <Button type="button" onClick={onClose} disabled={modalBusy}>Cancel</Button>
        </div>
      </form>
    </Modal>
  );
}

export default function Providers() {
  const [providers, setProviders] = useState<ProviderConnection[]>([]);
  const [loading, setLoading] = useState(true);
  const [loaded, setLoaded] = useState(false);
  const [status, setStatus] = useState<{ kind: "ok" | "err"; msg: string } | null>(null);
  const [editing, setEditing] = useState<ProviderConnection | null | undefined>(undefined);
  const [deleting, setDeleting] = useState<ProviderConnection | null>(null);
  const [busy, setBusy] = useState(false);
  const refresh = useCallback(async () => {
    setLoading(true);
    try {
      const data = await providerRequest<{ providers: ProviderConnection[] }>("/api/providers");
      setProviders(data.providers);
      setLoaded(true);
    } catch (err) {
      setStatus({ kind: "err", msg: err instanceof Error ? err.message : "Could not load providers" });
    } finally { setLoading(false); }
  }, []);
  useEffect(() => { void refresh(); }, [refresh]);
  const remove = async () => {
    if (!deleting) return;
    setBusy(true);
    try {
      await providerRequest("/api/providers/remove", { name: deleting.name, remove_models: true });
      setStatus({ kind: "ok", msg: `${deleting.name} deleted` });
      setDeleting(null);
      await refresh();
    } catch (err) {
      setStatus({ kind: "err", msg: err instanceof Error ? err.message : "Could not delete provider" });
    } finally { setBusy(false); }
  };
  return (
    <div style={{ padding: 16, fontFamily: "system-ui", height: "100%", overflow: "auto" }}>
      <div style={{ display: "flex", flexWrap: "wrap", gap: 8, alignItems: "center", marginBottom: 12 }}>
        <h2 style={{ margin: 0 }}>Providers</h2>
        <Badge label={String(providers.length)} variant="neutral" />
        <Button onClick={() => setEditing(null)}>+ Add provider</Button>
        <Button onClick={() => void refresh()} disabled={loading}>Refresh</Button>
        <Spinner loading={loading} />
      </div>
      <InlineStatus status={status} />
      {!loading && loaded && !providers.length && <EmptyState message="No providers configured. Add a provider to get started." />}
      <div style={{ display: "grid", gap: 12 }}>
      {providers.map(p => (
        <Panel key={p.name} title={p.name}>
          <div style={{ padding: 12 }}>
          <p style={{ margin: "0 0 6px" }}>{p.provider} · {p.auth_type}</p>
          <p style={{ overflowWrap: "anywhere", margin: "0 0 12px" }}>{p.endpoint || "CLI connection"}</p>
          <div style={{ display: "flex", flexWrap: "wrap", gap: 8 }}>
            <Button onClick={() => setEditing(p)}>Edit provider</Button>
            <Button variant="danger" onClick={() => { setStatus(null); setDeleting(p); }}>Delete provider</Button>
          </div>
          </div>
        </Panel>
      ))}
      </div>
      {editing !== undefined && <ProviderEditor connection={editing} onClose={() => setEditing(undefined)} onSaved={() => {
        setEditing(undefined); setStatus({ kind: "ok", msg: "Provider saved" }); void refresh();
      }} />}
      {deleting && <Modal open title={`Delete ${deleting.name}?`} onClose={() => { if (!busy) setDeleting(null); }} size="md">
        <p>{deleting.model_count ? `This removes the provider and its ${deleting.model_count} attached model(s) from routing.` : "This removes the provider connection."}</p>
        <InlineStatus status={status?.kind === "err" ? status : null} />
        <Button variant="danger" disabled={busy} onClick={() => void remove()}>{busy ? "Deleting…" : "Confirm delete"}</Button>{" "}
        <Button disabled={busy} onClick={() => setDeleting(null)}>Cancel</Button>
      </Modal>}
    </div>
  );
}
