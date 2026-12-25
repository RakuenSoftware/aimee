# Aimee Web Module

This directory documents the unified in-repo boundary for Aimee's web surfaces
prior to any future multi-repository extraction.

## Components
- `runtime-web/` — Runtime web backend (`aimee-runtime-web`, PAM/OIDC/embedded auth, SSE chat proxy, setup & VS Code bridge)
- `control-web/` — Shared `aimee-kb` administration console backend (`aimee-control-web`, OIDC/break-glass auth, deny-by-default proxy)
- `frontend/` — Shared React + TypeScript UI bundle (runtime chat/workflows/dashboard + KB console under `frontend/src/console/`)
- `server-go/modules/runtime-web/` — Runtime-web policy, webuser C runtime (`src/modules/runtime-web/webuser/`), and shared HTTP security helpers (`webcommon/`)
- `server-go/modules/control-web/` — Control-web route ACL policy
