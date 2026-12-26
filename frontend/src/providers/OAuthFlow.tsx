import { useCallback, useEffect, useRef, useState } from "react";
import { Button, InlineStatus } from "@rakuensoftware/smoothgui";
import { providerRequest } from "./api";

export type OAuthVendor = "claude" | "codex" | "gemini";

interface OAuthStartResponse {
  url: string;
  code?: string;
  session: string;
  needs_code_back?: boolean;
}

interface OAuthPollResponse {
  state?: string;
  agent?: string;
  error?: string;
}

interface OAuthSessionState {
  session: string;
  url: string;
  code: string;
  needsCodeBack: boolean;
}

const inputStyle: React.CSSProperties = {
  width: "100%",
  boxSizing: "border-box",
  padding: "6px 8px",
  marginTop: 4,
  fontFamily: "ui-monospace, monospace",
};

export interface OAuthFlowProps {
  vendor: OAuthVendor;
  label: string;
  reauthenticate?: boolean;
  disabled?: boolean;
  onAuthenticated: (agent: string) => void | Promise<void>;
  onBusyChange?: (busy: boolean) => void;
}

export default function OAuthFlow({
  vendor,
  label,
  reauthenticate = false,
  disabled = false,
  onAuthenticated,
  onBusyChange,
}: OAuthFlowProps) {
  const [oauth, setOauth] = useState<OAuthSessionState | null>(null);
  const [codeBack, setCodeBack] = useState("");
  const [busy, setBusy] = useState(false);
  const [polling, setPolling] = useState(false);
  const [signedIn, setSignedIn] = useState(false);
  const [error, setError] = useState("");
  const alive = useRef(true);
  const pollGen = useRef(0);

  useEffect(() => {
    alive.current = true;
    return () => {
      alive.current = false;
      pollGen.current++;
    };
  }, []);

  // Reset transient OAuth session if the operator switches to another vendor.
  useEffect(() => {
    pollGen.current++;
    setOauth(null);
    setCodeBack("");
    setBusy(false);
    setPolling(false);
    setSignedIn(false);
    setError("");
  }, [vendor]);

  useEffect(() => {
    onBusyChange?.(busy || polling);
  }, [busy, polling, onBusyChange]);

  const pollOnce = useCallback(
    async (session: string): Promise<"pending" | "authenticated" | "failed"> => {
      try {
        const r = await providerRequest<OAuthPollResponse>("/api/models/oauth/poll", {
          vendor,
          session,
        });
        if (r.state === "authenticated") {
          setSignedIn(true);
          await onAuthenticated(r.agent || vendor);
          return "authenticated";
        }
        if (r.state === "failed") {
          setError(r.error || "Sign-in failed or timed out.");
          return "failed";
        }
        return "pending";
      } catch (err) {
        setError(err instanceof Error ? err.message : "Could not check sign-in status.");
        return "failed";
      }
    },
    [vendor, onAuthenticated],
  );

  const runPoll = useCallback(
    async (session: string) => {
      const gen = ++pollGen.current;
      setPolling(true);
      for (let i = 0; i < 120 && alive.current && pollGen.current === gen; i++) {
        const state = await pollOnce(session);
        if (!alive.current || pollGen.current !== gen) return;
        if (state === "authenticated" || state === "failed") {
          setPolling(false);
          return;
        }
        await new Promise((res) => setTimeout(res, 3000));
      }
      if (alive.current && pollGen.current === gen) {
        setPolling(false);
        setError("Timed out waiting for sign-in.");
      }
    },
    [pollOnce],
  );

  const start = async () => {
    setBusy(true);
    setError("");
    setSignedIn(false);
    try {
      const r = await providerRequest<OAuthStartResponse>("/api/models/oauth/start", { vendor });
      const st: OAuthSessionState = {
        session: r.session,
        url: r.url,
        code: r.code || "",
        needsCodeBack: !!r.needs_code_back,
      };
      setOauth(st);
      setBusy(false);
      if (!st.needsCodeBack) {
        void runPoll(st.session);
      }
    } catch (err) {
      setError(err instanceof Error ? err.message : "Could not start sign-in.");
      setBusy(false);
    }
  };

  const submitCode = async () => {
    if (!oauth) return;
    if (!codeBack.trim()) {
      setError("Paste the authorization code shown after signing in.");
      return;
    }
    setBusy(true);
    setError("");
    try {
      await providerRequest("/api/models/oauth/code", {
        vendor,
        session: oauth.session,
        code: codeBack.trim(),
      });
      setBusy(false);
      void runPoll(oauth.session);
    } catch (err) {
      setError(err instanceof Error ? err.message : "Could not submit authorization code.");
      setBusy(false);
    }
  };

  if (signedIn) {
    return (
      <div style={{ display: "grid", gap: 8 }}>
        <InlineStatus status={{ kind: "ok", msg: `Signed in with ${label}` }} />
      </div>
    );
  }

  return (
    <div style={{ display: "grid", gap: 10 }}>
      {!oauth ? (
        <>
          <p style={{ margin: 0, fontSize: 13 }}>
            Aimee runs the {label} OAuth flow on the server and seals the resulting token into the
            vault — no API key is needed.
          </p>
          <div>
            <Button
              type="button"
              variant="primary"
              disabled={disabled || busy || polling}
              onClick={() => void start()}
            >
              {busy
                ? "Starting sign-in…"
                : reauthenticate
                  ? `Re-authenticate with ${label}`
                  : `Sign in with ${label}`}
            </Button>
          </div>
        </>
      ) : (
        <div style={{ display: "grid", gap: 10 }}>
          <div style={{ fontSize: 13 }}>
            1. Open this link and authorize:
            <div style={{ marginTop: 4, overflowWrap: "anywhere" }}>
              <a href={oauth.url} target="_blank" rel="noopener noreferrer">
                {oauth.url}
              </a>
            </div>
          </div>
          {oauth.code && (
            <div style={{ fontSize: 13 }}>
              2. Enter this one-time code:
              <div
                style={{
                  marginTop: 4,
                  padding: "6px 10px",
                  fontFamily: "ui-monospace, monospace",
                  fontWeight: 700,
                  letterSpacing: 1.5,
                }}
              >
                {oauth.code}
              </div>
            </div>
          )}
          {oauth.needsCodeBack && !polling && (
            <div style={{ display: "grid", gap: 8 }}>
              <label style={{ fontSize: 13 }}>
                Paste authorization code
                <input
                  style={inputStyle}
                  value={codeBack}
                  onChange={(e) => setCodeBack(e.target.value)}
                  placeholder="Paste code from browser"
                  disabled={disabled || busy}
                />
              </label>
              <div>
                <Button
                  type="button"
                  variant="primary"
                  disabled={disabled || busy || !codeBack.trim()}
                  onClick={() => void submitCode()}
                >
                  {busy ? "Submitting…" : "Submit code"}
                </Button>
              </div>
            </div>
          )}
          {polling && (
            <p style={{ margin: 0, fontSize: 13 }}>Waiting for {label} sign-in to complete…</p>
          )}
        </div>
      )}
      {error && <InlineStatus status={{ kind: "err", msg: error }} />}
    </div>
  );
}
