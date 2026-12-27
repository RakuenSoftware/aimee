import { useEffect } from "react";
import { Button, InlineStatus } from "@rakuensoftware/smoothgui";
import { useOAuthFlow, type OAuthVendor } from "./useOAuthFlow";

export type { OAuthVendor };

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
  const {
    oauth,
    codeBack,
    setCodeBack,
    busy,
    polling,
    signedIn,
    error,
    start,
    submitCode,
    reset,
  } = useOAuthFlow({
    onAuthenticated: (agent) => onAuthenticated(agent),
  });

  // Reset transient OAuth session if the operator switches to another vendor.
  useEffect(() => {
    reset();
  }, [vendor, reset]);

  useEffect(() => {
    onBusyChange?.(busy || polling);
  }, [busy, polling, onBusyChange]);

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
              onClick={() => void start(vendor)}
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
                  onClick={() => void submitCode(vendor)}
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
