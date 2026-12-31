#!/usr/bin/env python3
"""Auto-configuration, local UDS wiring, and aimee-native setup for aimee-embedded.

Stdlib-only helper used by install-embedded.sh and aimee-embedded-entrypoint:
- Discovers local OpenAI-compatible inference servers (SmoothInfer/Radiance, llama.cpp, vLLM,
  SGLang, Ollama) and idempotently syncs $AIMEE_HOME/aimee.yaml and $AIMEE_HOME/models.json
  without clobbering operator customizations.
- Auto-probes optional local Qdrant and embedder endpoints to enable typed facts when ready.
- Uses direct local Unix domain socket transport (unix:<AIMEE_HOME>/aimee-http.sock) with
  kernel SO_PEERCRED attestation for both the embedded thin client (`aimee` -> `aimee-embedded`)
  and `aimee-native` on the same box (zero HTTPS/TLS/mTLS ceremony required locally).
- Falls back cleanly to local UDS-minted mTLS enrollment only for older pre-UDS `aimee-native`
  binaries or explicit remote authority hookups (`hookup --mode remote`).
- Emits structured status JSON for `aimee-embedded-install status --json`.
"""

from __future__ import annotations

import argparse
import grp
import http.client
import json
import os
import pwd
import re
import shlex
import shutil
import socket
import stat
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request
from dataclasses import dataclass
from pathlib import Path
from typing import Any

DEFAULT_AIMEE_HOME = Path("/var/lib/aimee")
DEFAULT_ENV_FILE = Path("/etc/default/aimee-embedded")
DEFAULT_NATIVE_ENV_FILE = Path("/etc/default/aimee-native")
DEFAULT_NATIVE_ROOT = Path("/var/lib/aimee-native")
DEFAULT_RADIANCE_CONFIG = Path("/etc/smoothllm/radiance.yaml")
DEFAULT_API_PORT = 8743
DEFAULT_HTTP_PORT = 8740
DEFAULT_LLM_PORT = 8000
DEFAULT_NATIVE_LISTEN = "127.0.0.1:8001"
DEFAULT_NATIVE_STORE = "all"
DEFAULT_NATIVE_LIMIT_TOKENS = 2048
DEFAULT_NATIVE_BUDGET_TOKENS = 16384
DEFAULT_MODEL_TIMEOUT_MS = 900000

VALID_NATIVE_ENGINES = ("radiance", "llamacpp", "sglang", "mlx", "strata", "basalt")
ENGINE_SUBCOMMANDS = {
    "radiance": ("serve-radiance", "--radiance-url"),
    "llamacpp": ("serve-llamacpp", "--llamacpp-url"),
    "sglang": ("serve-sglang", "--sglang-url"),
    "mlx": ("serve-mlx", "--mlx-url"),
    "strata": ("serve-strata", "--strata-url"),
    "basalt": ("serve-basalt", "--basalt-url"),
}
COMMON_LOCAL_LLM_PROBES = (
    ("local-llm", "http://127.0.0.1:8000/v1", "radiance"),
    ("local-llamacpp", "http://127.0.0.1:8080/v1", "llamacpp"),
    ("local-sglang", "http://127.0.0.1:30000/v1", "sglang"),
    ("local-ollama", "http://127.0.0.1:11434/v1", "radiance"),
)
EMBEDDED_MODEL_ROLES = [
    "code",
    "explain",
    "refactor",
    "draft",
    "execute",
    "summarize",
    "format",
    "reason",
    "search",
    "all",
]


@dataclass(frozen=True)
class LlmEndpoint:
    provider_name: str
    host: str
    port: int
    base_url: str
    default_model: str
    models: tuple[str, ...]
    source: str
    engine: str

    def to_dict(self) -> dict[str, Any]:
        return {
            "provider": self.provider_name,
            "host": self.host,
            "port": self.port,
            "base_url": self.base_url,
            "default_model": self.default_model,
            "models": list(self.models),
            "source": self.source,
            "engine": self.engine,
        }


def _atomic_write_text(
    path: Path,
    content: str,
    *,
    mode: int = 0o600,
    owner: str | None = None,
) -> bool:
    if path.is_symlink():
        raise ValueError(f"refusing to write through symlink: {path}")
    existing = ""
    existing_stat: os.stat_result | None = None
    if path.is_file():
        existing_stat = path.stat()
        existing = path.read_text(encoding="utf-8", errors="replace")
    changed = existing != content
    path.parent.mkdir(parents=True, exist_ok=True)
    if changed:
        fd, tmp_name = tempfile.mkstemp(prefix=f".{path.name}.", dir=str(path.parent))
        try:
            with os.fdopen(fd, "w", encoding="utf-8") as handle:
                handle.write(content)
                handle.flush()
                os.fsync(handle.fileno())
            eff_mode = (existing_stat.st_mode & 0o7777) if (existing_stat and owner is None) else mode
            os.chmod(tmp_name, eff_mode)
            if owner is not None:
                _chown_path(Path(tmp_name), owner)
            elif existing_stat is not None and os.geteuid() == 0:
                try:
                    os.chown(tmp_name, existing_stat.st_uid, existing_stat.st_gid)
                except OSError:
                    pass
            os.replace(tmp_name, path)
        except Exception:
            try:
                os.unlink(tmp_name)
            except OSError:
                pass
            raise
    else:
        try:
            os.chmod(path, mode)
        except OSError:
            pass
        _chown_path(path, owner)
    return changed


def _parse_owner(owner: str | None) -> tuple[int, int] | None:
    if not owner or os.geteuid() != 0:
        return None
    parts = owner.split(":", 1)
    user_name = parts[0].strip()
    group_name = parts[1].strip() if len(parts) > 1 and parts[1].strip() else ""
    try:
        pw = pwd.getpwnam(user_name)
    except KeyError:
        return None
    uid = pw.pw_uid
    gid = pw.pw_gid
    if group_name:
        try:
            gid = grp.getgrnam(group_name).gr_gid
        except KeyError:
            pass
    return uid, gid


def _chown_path(path: Path, owner: str | None) -> None:
    ids = _parse_owner(owner)
    if ids is None:
        return
    try:
        os.chown(path, ids[0], ids[1])
    except OSError:
        pass


def _normalize_openai_base_url(raw_url: str) -> tuple[str, str, int]:
    url = raw_url.strip().rstrip("/")
    parsed = urllib.parse.urlparse(url)
    host = parsed.hostname or "127.0.0.1"
    port = parsed.port or (443 if parsed.scheme == "https" else 80)
    if not parsed.path or parsed.path == "/":
        base_url = f"{url}/v1"
    elif parsed.path.endswith("/v1"):
        base_url = url
    else:
        base_url = url
    return base_url, host, port


def _parse_radiance_yaml(path: Path) -> tuple[int, list[str]]:
    """Minimal stdlib parser for /etc/smoothllm/radiance.yaml server.port and models keys."""
    port = DEFAULT_LLM_PORT
    models: list[str] = []
    if not path.is_file() or path.is_symlink():
        return port, models
    section = ""
    for raw_line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        line = raw_line.split("#", 1)[0].rstrip()
        if not line.strip():
            continue
        indent = len(line) - len(line.lstrip(" "))
        stripped = line.strip()
        if indent == 0 and stripped.endswith(":"):
            section = stripped[:-1].strip()
            continue
        if section == "server" and indent > 0 and stripped.startswith("port:"):
            val = stripped.split(":", 1)[1].strip().strip("'\"")
            try:
                p = int(val)
                if 1 <= p <= 65535:
                    port = p
            except ValueError:
                pass
        elif section == "models" and indent == 2 and stripped.endswith(":"):
            model_id = stripped[:-1].strip().strip("'\"")
            if model_id:
                models.append(model_id)
    return port, models


def probe_openai_models(base_url: str, *, timeout: float = 2.0) -> list[str]:
    url = f"{base_url.rstrip('/')}/models"
    req = urllib.request.Request(url, headers={"Accept": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            if getattr(resp, "status", 200) != 200:
                return []
            payload = json.loads(resp.read().decode("utf-8", errors="replace"))
    except (OSError, urllib.error.URLError, ValueError):
        return []
    data = payload.get("data")
    if not isinstance(data, list):
        return []
    out: list[str] = []
    for item in data:
        if isinstance(item, dict):
            mid = item.get("id")
            if isinstance(mid, str) and mid.strip():
                out.append(mid.strip())
    return out


def discover_local_llm(
    *,
    llm_url: str = "",
    llm_model: str = "",
    provider_name: str = "",
    engine_hint: str = "radiance",
    radiance_config: Path = DEFAULT_RADIANCE_CONFIG,
    probe_live: bool = True,
    probe_common_ports: bool = True,
    timeout: float = 1.5,
) -> LlmEndpoint | None:
    """Discover a local OpenAI-compatible inference endpoint and active model(s)."""
    engine = engine_hint if engine_hint in VALID_NATIVE_ENGINES else "radiance"
    if llm_url:
        base_url, host, port = _normalize_openai_base_url(llm_url)
        live = probe_openai_models(base_url, timeout=timeout) if probe_live else []
        if llm_model:
            models = (llm_model,) + tuple(m for m in live if m != llm_model)
            source = "explicit_flag"
        elif live:
            models = tuple(live)
            source = "live_v1_models"
        else:
            models = ("default",)
            source = "explicit_url_fallback"
        return LlmEndpoint(
            provider_name=provider_name or "local-llm",
            host=host,
            port=port,
            base_url=base_url,
            default_model=models[0],
            models=models,
            source=source,
            engine=engine,
        )

    if radiance_config.is_file():
        rport, rmodels = _parse_radiance_yaml(radiance_config)
        base_url = f"http://127.0.0.1:{rport}/v1"
        live = probe_openai_models(base_url, timeout=timeout) if probe_live else []
        if live:
            models = tuple(live)
            source = "live_v1_models"
        elif llm_model:
            models = (llm_model,)
            source = "explicit_model"
        elif rmodels:
            models = tuple(rmodels)
            source = "radiance_yaml"
        else:
            models = ("default",)
            source = "radiance_default"
        return LlmEndpoint(
            provider_name=provider_name or "smooth-radiance",
            host="127.0.0.1",
            port=rport,
            base_url=base_url,
            default_model=models[0],
            models=models,
            source=source,
            engine="radiance",
        )

    if probe_live and probe_common_ports:
        for pname, cand_url, cand_engine in COMMON_LOCAL_LLM_PROBES:
            live = probe_openai_models(cand_url, timeout=timeout)
            if live:
                _, host, port = _normalize_openai_base_url(cand_url)
                chosen_models = (
                    (llm_model,) + tuple(m for m in live if m != llm_model)
                    if llm_model
                    else tuple(live)
                )
                return LlmEndpoint(
                    provider_name=provider_name or pname,
                    host=host,
                    port=port,
                    base_url=cand_url,
                    default_model=chosen_models[0],
                    models=chosen_models,
                    source="live_v1_models",
                    engine=engine_hint or cand_engine,
                )

    return None


def probe_local_qdrant(url: str = "http://127.0.0.1:6333", *, timeout: float = 1.0) -> str:
    base = url.rstrip("/")
    for suffix in ("/readyz", "/healthz", "/collections"):
        try:
            with urllib.request.urlopen(f"{base}{suffix}", timeout=timeout) as resp:
                if getattr(resp, "status", 0) == 200:
                    return base
        except (OSError, urllib.error.URLError):
            continue
    return ""


def probe_local_embedder(url: str = "http://127.0.0.1:8081", *, timeout: float = 1.0) -> str:
    base = url.rstrip("/")
    try:
        with urllib.request.urlopen(f"{base}/health", timeout=timeout) as resp:
            if getattr(resp, "status", 0) == 200:
                body = resp.read().decode("utf-8", errors="replace")
                if "embedding_identity_digest" in body or "ok" in body.lower():
                    return base
    except (OSError, urllib.error.URLError):
        pass
    return ""


def render_embedded_aimee_yaml(*, api_port: int = DEFAULT_API_PORT, http_port: int = DEFAULT_HTTP_PORT) -> str:
    return (
        "# Auto-configured by aimee-embedded-configure (embedded deployment profile)\n"
        "aimee:\n"
        "  api:\n"
        f"    http_port: {http_port}\n"
        f"    tls_port: {api_port}\n"
        "    mtls: optional\n"
        "    rate_limit_per_min: 0\n"
        '    remote_writes: "off"\n'
        "ensemble:\n"
        "  enabled: false\n"
    )


def sync_aimee_yaml(
    aimee_home: Path,
    *,
    api_port: int = DEFAULT_API_PORT,
    http_port: int = DEFAULT_HTTP_PORT,
    owner: str = "aimee:aimee",
    overwrite: bool = False,
    preserve_ports: bool = False,
) -> bool:
    yaml_path = aimee_home / "aimee.yaml"
    if yaml_path.is_symlink():
        raise ValueError(f"refusing to write aimee.yaml through symlink: {yaml_path}")
    if yaml_path.is_file() and not overwrite:
        existing = yaml_path.read_text(encoding="utf-8", errors="replace")
        if "Auto-configured by aimee-embedded-configure" not in existing:
            return False
        if preserve_ports:
            # Boot-sync must never clobber custom http_port/tls_port written during install/configure.
            m_http = re.search(r"^\s*http_port:\s*(\d+)\s*$", existing, re.MULTILINE)
            m_tls = re.search(r"^\s*tls_port:\s*(\d+)\s*$", existing, re.MULTILINE)
            if m_http:
                http_port = int(m_http.group(1))
            if m_tls:
                api_port = int(m_tls.group(1))
    return _atomic_write_text(
        yaml_path,
        render_embedded_aimee_yaml(api_port=api_port, http_port=http_port),
        mode=0o600,
        owner=owner,
    )


def sync_models_json(
    models_path: Path,
    endpoint: LlmEndpoint,
    *,
    owner: str = "aimee:aimee",
) -> bool:
    """Idempotently register the discovered local OpenAI-compatible provider in models.json."""
    if models_path.is_symlink():
        raise ValueError(f"refusing to write models.json through symlink: {models_path}")
    doc: dict[str, Any] = {}
    if models_path.is_file():
        try:
            loaded = json.loads(models_path.read_text(encoding="utf-8", errors="replace"))
            if isinstance(loaded, dict):
                doc = loaded
        except ValueError:
            doc = {}

    providers = doc.get("providers")
    if not isinstance(providers, list):
        providers = []
    models = doc.get("models")
    if not isinstance(models, list):
        models = []

    managed_provider = {
        "name": endpoint.provider_name,
        "provider": "openai",
        "endpoint": endpoint.base_url,
        "auth_type": "none",
    }
    updated_provider = False
    for idx, item in enumerate(providers):
        if isinstance(item, dict) and item.get("name") == endpoint.provider_name:
            providers[idx] = {**item, **managed_provider}
            updated_provider = True
            break
    if not updated_provider:
        providers.append(managed_provider)

    managed_model_defaults: dict[str, Any] = {
        "name": endpoint.provider_name,
        "registration": endpoint.provider_name,
        "provider": "openai",
        "auth_type": "none",
        "endpoint": endpoint.base_url,
        "model": endpoint.default_model,
        "enabled": True,
        "tools_enabled": True,
        "max_tokens": 8192,
        "max_turns": -1,
        "max_parallel": 3,
        "timeout_ms": DEFAULT_MODEL_TIMEOUT_MS,
        "roles": list(EMBEDDED_MODEL_ROLES),
    }
    updated_model = False
    for idx, item in enumerate(models):
        if isinstance(item, dict) and item.get("name") == endpoint.provider_name:
            merged = {**managed_model_defaults, **item}
            merged["endpoint"] = endpoint.base_url
            merged["model"] = endpoint.default_model
            merged["provider"] = "openai"
            merged["auth_type"] = "none"
            merged["registration"] = endpoint.provider_name
            models[idx] = merged
            updated_model = True
            break
    if not updated_model:
        models.append(managed_model_defaults)

    if not doc.get("default_agent"):
        doc["default_agent"] = endpoint.provider_name
    doc["providers"] = providers
    doc["models"] = models
    rendered = json.dumps(doc, indent=2) + "\n"
    return _atomic_write_text(models_path, rendered, mode=0o600, owner=owner)


def merge_env_file(existing_text: str, updates: dict[str, str]) -> str:
    lines = existing_text.splitlines() if existing_text else []
    seen: set[str] = set()
    out: list[str] = []
    for line in lines:
        stripped = line.strip()
        if not stripped or stripped.startswith("#") or "=" not in stripped:
            out.append(line)
            continue
        key, _ = stripped.split("=", 1)
        key = key.strip()
        if key in updates:
            out.append(f"{key}={updates[key]}")
            seen.add(key)
        else:
            out.append(line)
    for key, val in updates.items():
        if key not in seen:
            out.append(f"{key}={val}")
    return "\n".join(out) + "\n"


def read_env_map(path: Path) -> dict[str, str]:
    out: dict[str, str] = {}
    if not path.is_file():
        return out
    for raw in path.read_text(encoding="utf-8", errors="replace").splitlines():
        stripped = raw.strip()
        if not stripped or stripped.startswith("#") or "=" not in stripped:
            continue
        k, v = stripped.split("=", 1)
        out[k.strip()] = v.strip().strip('"').strip("'")
    return out


class _UnixHTTPConnection(http.client.HTTPConnection):
    def __init__(self, socket_path: str, timeout: float = 5.0) -> None:
        super().__init__("localhost", timeout=timeout)
        self._socket_path = socket_path

    def connect(self) -> None:
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        sock.settimeout(self.timeout)
        sock.connect(self._socket_path)
        self.sock = sock


def uds_json_request(
    socket_path: Path,
    method: str,
    path: str,
    payload: dict[str, Any] | None = None,
    *,
    timeout: float = 5.0,
) -> tuple[int, dict[str, Any]]:
    body = json.dumps(payload).encode("utf-8") if payload is not None else None
    headers = {"Accept": "application/json"}
    if body is not None:
        headers["Content-Type"] = "application/json"
    conn = _UnixHTTPConnection(str(socket_path), timeout=timeout)
    try:
        conn.request(method, path, body=body, headers=headers)
        resp = conn.getresponse()
        raw = resp.read().decode("utf-8", errors="replace")
        try:
            data = json.loads(raw) if raw.strip() else {}
        except ValueError:
            data = {"raw": raw}
        return resp.status, data if isinstance(data, dict) else {"data": data}
    finally:
        conn.close()


def _uds_request_as_user(
    socket_path: Path,
    method: str,
    path: str,
    payload: dict[str, Any] | None = None,
    *,
    run_as_user: str = "aimee",
    timeout: float = 5.0,
) -> tuple[int, dict[str, Any]]:
    """Perform a UDS HTTP JSON call under the server owner's UID when running as root."""
    if os.geteuid() == 0 and run_as_user and shutil.which("runuser"):
        try:
            pwd.getpwnam(run_as_user)
        except KeyError:
            return uds_json_request(socket_path, method, path, payload, timeout=timeout)
        helper = (
            "import http.client, json, socket, sys\n"
            "sock_path, method, req_path, raw_body, to = sys.argv[1:6]\n"
            "class U(http.client.HTTPConnection):\n"
            "  def connect(self):\n"
            "    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)\n"
            "    s.settimeout(float(to))\n"
            "    s.connect(sock_path)\n"
            "    self.sock = s\n"
            "c = U('localhost', timeout=float(to))\n"
            "hdr = {'Accept': 'application/json'}\n"
            "body = None\n"
            "if raw_body:\n"
            "  hdr['Content-Type'] = 'application/json'\n"
            "  body = raw_body.encode('utf-8')\n"
            "c.request(method, req_path, body=body, headers=hdr)\n"
            "r = c.getresponse()\n"
            "print(json.dumps({'status': r.status, 'body': r.read().decode('utf-8', 'replace')}))\n"
        )
        raw_body = json.dumps(payload) if payload is not None else ""
        proc = subprocess.run(
            [
                "runuser",
                "-u",
                run_as_user,
                "--",
                sys.executable,
                "-c",
                helper,
                str(socket_path),
                method,
                path,
                raw_body,
                str(timeout),
            ],
            capture_output=True,
            text=True,
            timeout=timeout + 3.0,
            check=False,
        )
        if proc.returncode != 0 or not proc.stdout.strip():
            return 0, {"error": proc.stderr.strip() or f"runuser exit {proc.returncode}"}
        try:
            wrapper = json.loads(proc.stdout)
            status = int(wrapper.get("status", 0))
            body_text = str(wrapper.get("body", ""))
            parsed = json.loads(body_text) if body_text.strip() else {}
            return status, parsed if isinstance(parsed, dict) else {"data": parsed}
        except ValueError:
            return 0, {"error": "malformed UDS response"}
    return uds_json_request(socket_path, method, path, payload, timeout=timeout)


def verify_mtls_profile(profile_dir: Path) -> dict[str, Any]:
    issues: list[str] = []
    enrolled = True
    secure = True
    endpoint = ""
    if not profile_dir.is_dir() or profile_dir.is_symlink():
        enrolled = False
        secure = False
        issues.append(f"profile directory missing or symlink: {profile_dir}")
    else:
        dmode = stat.S_IMODE(os.lstat(profile_dir).st_mode)
        if dmode != 0o700:
            secure = False
            issues.append(f"profile directory mode is {oct(dmode)}, expected 0o700")
        for rel in ("remote.conf", "tls/client.crt", "tls/client.key", "remote-ca.pem"):
            fpath = profile_dir / rel
            if fpath.is_symlink():
                enrolled = False
                secure = False
                issues.append(f"{rel} must not be a symlink")
            elif not fpath.is_file():
                enrolled = False
                issues.append(f"missing {rel}")
            else:
                fmode = stat.S_IMODE(os.lstat(fpath).st_mode)
                if fmode != 0o600:
                    secure = False
                    issues.append(f"{rel} mode is {oct(fmode)}, expected 0o600")
        rc_path = profile_dir / "remote.conf"
        if rc_path.is_file() and not rc_path.is_symlink():
            first_line = rc_path.read_text(encoding="utf-8", errors="replace").splitlines()
            if first_line:
                endpoint = first_line[0].strip()
    return {
        "profile_dir": str(profile_dir),
        "endpoint": endpoint,
        "enrolled": enrolled,
        "secure": secure,
        "issues": issues,
    }


def fix_profile_permissions(profile_dir: Path, profile_owner: str | None = None) -> None:
    tls_dir = profile_dir / "tls"
    tls_dir.mkdir(parents=True, exist_ok=True)
    os.chmod(profile_dir, 0o700)
    os.chmod(tls_dir, 0o700)
    for rel in ("remote.conf", "tls/client.crt", "tls/client.key", "remote-ca.pem"):
        fpath = profile_dir / rel
        if fpath.is_file() and not fpath.is_symlink():
            os.chmod(fpath, 0o600)
    ids = _parse_owner(profile_owner)
    if ids is not None:
        for root, dirs, files in os.walk(profile_dir):
            try:
                os.chown(root, ids[0], ids[1])
            except OSError:
                pass
            for name in dirs + files:
                p = Path(root) / name
                if not p.is_symlink():
                    try:
                        os.chown(p, ids[0], ids[1])
                    except OSError:
                        pass


def _tcp_port_open(host: str, port: int, timeout: float = 1.0) -> bool:
    try:
        with socket.create_connection((host, port), timeout=timeout):
            return True
    except OSError:
        return False


def auto_enroll_local_client(
    *,
    aimee_home: Path,
    profile_dir: Path,
    cli_bin: Path,
    api_port: int = DEFAULT_API_PORT,
    profile_owner: str | None = None,
    server_user: str = "aimee",
    wait_seconds: float = 30.0,
    force: bool = False,
) -> dict[str, Any]:
    """Idempotently enroll a local thin-client profile against the local embedded server over UDS."""
    endpoint = f"https://127.0.0.1:{api_port}"
    existing = verify_mtls_profile(profile_dir)
    if (
        not force
        and existing["enrolled"]
        and existing["endpoint"].rstrip("/") == endpoint.rstrip("/")
    ):
        fix_profile_permissions(profile_dir, profile_owner)
        return {
            "ok": True,
            "enrolled": True,
            "already_enrolled": True,
            "endpoint": endpoint,
            "profile_dir": str(profile_dir),
        }

    if not cli_bin.is_file() or not os.access(cli_bin, os.X_OK):
        return {
            "ok": False,
            "enrolled": False,
            "error": f"aimee thin CLI not found at {cli_bin}",
            "endpoint": endpoint,
            "profile_dir": str(profile_dir),
        }

    sock_path = aimee_home / "aimee-http.sock"
    deadline = time.monotonic() + max(1.0, wait_seconds)
    server_ready = False
    while time.monotonic() < deadline:
        if sock_path.exists() and _tcp_port_open("127.0.0.1", api_port, timeout=1.0):
            st, _ = _uds_request_as_user(sock_path, "GET", "/v1/health", run_as_user=server_user)
            if st == 200:
                server_ready = True
                break
        time.sleep(0.5)

    if not server_ready:
        return {
            "ok": False,
            "enrolled": False,
            "error": f"local embedded server not ready on {sock_path} / 127.0.0.1:{api_port}",
            "endpoint": endpoint,
            "profile_dir": str(profile_dir),
        }

    st, api_status = _uds_request_as_user(
        sock_path, "GET", "/v1/api/status", run_as_user=server_user
    )
    if st != 200:
        return {
            "ok": False,
            "enrolled": False,
            "error": f"/v1/api/status failed over UDS (status={st})",
            "endpoint": endpoint,
            "profile_dir": str(profile_dir),
        }

    if not api_status.get("bearer_configured"):
        en_st, _ = _uds_request_as_user(
            sock_path, "POST", "/v1/api/enable", {}, run_as_user=server_user
        )
        if en_st != 200:
            return {
                "ok": False,
                "enrolled": False,
                "error": f"/v1/api/enable failed over UDS (status={en_st})",
                "endpoint": endpoint,
                "profile_dir": str(profile_dir),
            }

    mint_st, minted = _uds_request_as_user(
        sock_path, "POST", "/v1/api/enroll_bearer", {}, run_as_user=server_user
    )
    token = str(minted.get("bearer_token") or "").strip() if mint_st == 200 else ""
    if not token:
        return {
            "ok": False,
            "enrolled": False,
            "error": f"/v1/api/enroll_bearer failed over UDS (status={mint_st})",
            "endpoint": endpoint,
            "profile_dir": str(profile_dir),
        }

    (profile_dir / "tls").mkdir(parents=True, exist_ok=True)
    os.chmod(profile_dir, 0o700)
    os.chmod(profile_dir / "tls", 0o700)

    cli_env = dict(os.environ)
    cli_env["AIMEE_HOME"] = str(profile_dir)
    cli_env["AIMEE_TRANSPORT_SERVER_KEEPALIVE_ENABLED"] = "0"
    proc = subprocess.run(
        [str(cli_bin), "remote", "set", endpoint, "--token-stdin"],
        input=token + "\n",
        text=True,
        capture_output=True,
        env=cli_env,
        timeout=30.0,
        check=False,
    )
    token = ""  # drop reference immediately
    fix_profile_permissions(profile_dir, profile_owner)
    verified = verify_mtls_profile(profile_dir)
    if proc.returncode != 0 or not verified["enrolled"]:
        return {
            "ok": False,
            "enrolled": verified["enrolled"],
            "error": (proc.stderr or proc.stdout or f"remote set rc={proc.returncode}").strip(),
            "endpoint": endpoint,
            "profile_dir": str(profile_dir),
            "mtls_profile": verified,
        }
    return {
        "ok": True,
        "enrolled": True,
        "already_enrolled": False,
        "endpoint": endpoint,
        "profile_dir": str(profile_dir),
        "mtls_profile": verified,
    }


def resolve_aimee_native_bin(explicit: str = "", prefix: Path = Path("/usr/local")) -> Path | None:
    candidates: list[Path] = []
    if explicit:
        candidates.append(Path(explicit))
    candidates.extend(
        [
            prefix / "bin" / "aimee-native",
            Path("/usr/bin/aimee-native"),
            Path("/usr/local/bin/aimee-native"),
        ]
    )
    which_hit = shutil.which("aimee-native")
    if which_hit:
        candidates.append(Path(which_hit))
    for cand in candidates:
        if cand.is_file() and os.access(cand, os.X_OK):
            return cand
    return None


def _probe_binary_version(binary: Path | None) -> str:
    if binary is None or not binary.is_file():
        return ""
    try:
        proc = subprocess.run(
            [str(binary), "--version"],
            capture_output=True,
            text=True,
            timeout=5.0,
            check=False,
        )
        out = (proc.stdout or proc.stderr or "").strip()
        return out.splitlines()[0] if out else ""
    except (OSError, subprocess.TimeoutExpired):
        return ""


def _build_native_serve_args(
    *,
    native_root: Path,
    engine: str,
    listen: str,
    llm_base_url: str,
    model: str,
    store: str = DEFAULT_NATIVE_STORE,
    limit_tokens: int = DEFAULT_NATIVE_LIMIT_TOKENS,
    budget_tokens: int = DEFAULT_NATIVE_BUDGET_TOKENS,
    native_tools: bool = True,
) -> str:
    eng = engine if engine in ENGINE_SUBCOMMANDS else "radiance"
    subcmd, url_flag = ENGINE_SUBCOMMANDS[eng]
    backend_url = llm_base_url.rstrip("/")
    if backend_url.endswith("/v1"):
        backend_url = backend_url[:-3]
    parts = [
        "--root",
        str(native_root),
        subcmd,
        "--listen",
        listen,
        url_flag,
        backend_url,
        "--model",
        model or "default",
        "--store",
        store,
        "--limit-tokens",
        str(limit_tokens),
        "--native-budget-tokens",
        str(budget_tokens),
    ]
    if native_tools:
        parts.append("--native-tools")
    return " ".join(shlex.quote(p).replace("%", "%%") for p in parts)


def _native_supports_embedded_uds(native_bin: Path) -> bool:
    """Return True if the installed aimee-native binary supports `connect-embedded` (local UDS)."""
    try:
        proc = subprocess.run(
            [str(native_bin), "connect-embedded", "--help"],
            capture_output=True,
            text=True,
            timeout=5.0,
            check=False,
        )
        return proc.returncode == 0
    except (OSError, subprocess.TimeoutExpired):
        return False


def _ensure_user_in_group(user: str, group: str) -> bool:
    """Idempotently add a local service/operator user to the server group for local UDS access."""
    if os.geteuid() != 0 or not user or user == "root" or not group:
        return False
    try:
        pwd.getpwnam(user)
        gr = grp.getgrnam(group)
    except KeyError:
        return False
    if user in gr.gr_mem:
        return True
    usermod = shutil.which("usermod")
    if not usermod:
        return False
    proc = subprocess.run([usermod, "-aG", group, user], capture_output=True, check=False)
    return proc.returncode == 0


def configure_aimee_native(
    *,
    native_bin: Path | None,
    native_root: Path,
    profile_dir: Path,
    aimee_home: Path = DEFAULT_AIMEE_HOME,
    server_user: str = "aimee",
    profile_owner: str | None = None,
    native_env_file: Path | None = None,
    smoothllm: bool = False,
    prefer_local_uds: bool = True,
    endpoint: LlmEndpoint | None = None,
    native_engine: str = "",
    native_listen: str = DEFAULT_NATIVE_LISTEN,
    native_model: str = "",
    native_store: str = DEFAULT_NATIVE_STORE,
    native_limit_tokens: int = DEFAULT_NATIVE_LIMIT_TOKENS,
    native_budget_tokens: int = DEFAULT_NATIVE_BUDGET_TOKENS,
    native_tools: bool = True,
    wait_seconds: float = 0.0,
) -> dict[str, Any]:
    """Connect aimee-native directly over local embedded UDS (preferred on same box) or mTLS."""
    if native_bin is None or not native_bin.is_file():
        return {
            "ok": True,
            "installed": False,
            "connected": False,
            "transport": "",
            "root_dir": str(native_root),
            "reason": "aimee-native binary not installed",
        }

    native_root.mkdir(parents=True, exist_ok=True)
    slots_dir = native_root / "slots"
    slots_dir.mkdir(parents=True, exist_ok=True)
    if not smoothllm:
        os.chmod(native_root, 0o750)
        os.chmod(slots_dir, 0o750)
    _chown_path(native_root, profile_owner)
    _chown_path(slots_dir, profile_owner)

    run_user = ""
    if profile_owner:
        run_user = profile_owner.split(":", 1)[0].strip()

    def _run_native(argv: list[str]) -> subprocess.CompletedProcess[str]:
        cmd = [str(native_bin), *argv]
        if os.geteuid() == 0 and run_user and run_user != "root" and shutil.which("runuser"):
            try:
                pwd.getpwnam(run_user)
                cmd = ["runuser", "-u", run_user, "--", *cmd]
            except KeyError:
                pass
        return subprocess.run(cmd, capture_output=True, text=True, timeout=20.0, check=False)

    mtls = verify_mtls_profile(profile_dir)
    # If an explicit remote https:// authority is enrolled (not loopback), keep remote mTLS;
    # otherwise on the same host prefer direct local UDS (zero HTTPS/TLS/mTLS).
    remote_mtls_active = bool(
        mtls["enrolled"]
        and mtls["endpoint"]
        and not re.match(r"^https://(127\.0\.0\.1|localhost|\[::1\])(:[0-9]+)?(/.*)?$", mtls["endpoint"])
    )

    sock_path = aimee_home / "aimee-http.sock"
    if prefer_local_uds and not remote_mtls_active and wait_seconds > 0 and not sock_path.exists():
        deadline = time.monotonic() + wait_seconds
        while not sock_path.exists() and time.monotonic() < deadline:
            time.sleep(0.25)
    connected = False
    transport = ""
    connect_err = ""

    if prefer_local_uds and not remote_mtls_active and sock_path.exists() and _native_supports_embedded_uds(native_bin):
        if run_user and run_user != server_user:
            _ensure_user_in_group(run_user, server_user)
        proc = _run_native(
            [
                "--root",
                str(native_root),
                "connect-embedded",
                "--socket",
                str(sock_path),
            ]
        )
        if proc.returncode == 0:
            connected = True
            transport = "unix"
        else:
            connect_err = (proc.stderr or proc.stdout or f"connect-embedded rc={proc.returncode}").strip()

    if not connected and mtls["enrolled"]:
        proc = _run_native(
            [
                "--root",
                str(native_root),
                "connect-aimee",
                "--aimee-home",
                str(profile_dir),
            ]
        )
        if proc.returncode == 0:
            connected = True
            transport = "mtls"
            connect_err = ""
        else:
            connect_err = (proc.stderr or proc.stdout or f"connect-aimee rc={proc.returncode}").strip()
    elif not connected and not connect_err:
        connect_err = (
            f"local embedded socket not ready ({sock_path}) and thin-client mTLS profile not enrolled"
        )

    env_written = False
    if native_env_file is not None and not smoothllm:
        llm_url = endpoint.base_url if endpoint else f"http://127.0.0.1:{DEFAULT_LLM_PORT}/v1"
        eng = native_engine or (endpoint.engine if endpoint else "radiance")
        mdl = native_model or (endpoint.default_model if endpoint else "default")
        args_str = _build_native_serve_args(
            native_root=native_root,
            engine=eng,
            listen=native_listen,
            llm_base_url=llm_url,
            model=mdl,
            store=native_store,
            limit_tokens=native_limit_tokens,
            budget_tokens=native_budget_tokens,
            native_tools=native_tools,
        )
        existing = (
            native_env_file.read_text(encoding="utf-8", errors="replace")
            if native_env_file.is_file()
            else ""
        )
        updates = {
            "AIMEE_NATIVE_ROOT": str(native_root),
            "AIMEE_NATIVE_ENGINE": eng,
            "AIMEE_NATIVE_LISTEN": native_listen,
            "AIMEE_NATIVE_LLM_URL": llm_url,
            "AIMEE_NATIVE_MODEL": mdl,
            "AIMEE_NATIVE_STORE": native_store,
            "AIMEE_NATIVE_LIMIT_TOKENS": str(native_limit_tokens),
            "AIMEE_NATIVE_BUDGET_TOKENS": str(native_budget_tokens),
            "AIMEE_NATIVE_TOOLS": "1" if native_tools else "0",
            "AIMEE_NATIVE_ARGS": f'"{args_str}"',
        }
        merged = merge_env_file(existing, updates)
        env_written = _atomic_write_text(native_env_file, merged, mode=0o640)

    return {
        "ok": connected or (not sock_path.exists() and not mtls["enrolled"]),
        "installed": True,
        "binary_path": str(native_bin),
        "version": _probe_binary_version(native_bin),
        "root_dir": str(native_root),
        "connected": connected,
        "transport": transport,
        "env_written": env_written,
        "error": connect_err,
    }


def inspect_embedded_extras(
    *,
    prefix: Path,
    aimee_home: Path,
    native_root: Path,
    native_bin_arg: str = "",
    native_service: str = "aimee-native.service",
) -> dict[str, Any]:
    """Return structured JSON describing full thin client, local LLM models.json, and aimee-native."""
    cli_bin = prefix / "bin" / "aimee"
    embedded_bin = prefix / "bin" / "aimee-embedded"
    lib_so = prefix / "lib" / "libaimee-client.so"
    sdk_header = prefix / "include" / "aimee-client" / "cli_client.h"
    pkg_pc = prefix / "lib" / "pkgconfig" / "aimee-client.pc"
    proxy_unit = prefix / "lib" / "systemd" / "user" / "aimee-proxy.service"
    if not proxy_unit.is_file():
        alt = Path("/etc/systemd/user/aimee-proxy.service")
        if alt.is_file():
            proxy_unit = alt

    embedded_multicall = False
    try:
        if cli_bin.exists() and embedded_bin.exists():
            embedded_multicall = cli_bin.resolve() == embedded_bin.resolve()
    except OSError:
        embedded_multicall = False

    thin_client = {
        "cli_installed": cli_bin.is_file() and os.access(cli_bin, os.X_OK),
        "cli_path": str(cli_bin),
        "embedded_binary_installed": embedded_bin.is_file() and os.access(embedded_bin, os.X_OK),
        "embedded_multicall": embedded_multicall,
        "local_transport": f"unix:{aimee_home / 'aimee-http.sock'}",
        "lib_installed": lib_so.is_file(),
        "sdk_header_installed": sdk_header.is_file(),
        "pkgconfig_installed": pkg_pc.is_file(),
        "proxy_unit_installed": proxy_unit.is_file(),
    }

    models_path = aimee_home / "models.json"
    local_llm: dict[str, Any] = {
        "models_json_present": models_path.is_file(),
        "default_agent": "",
        "endpoint": "",
        "model": "",
    }
    if models_path.is_file() and not models_path.is_symlink():
        try:
            doc = json.loads(models_path.read_text(encoding="utf-8", errors="replace"))
            if isinstance(doc, dict):
                default_agent = str(doc.get("default_agent") or "")
                local_llm["default_agent"] = default_agent
                for m in doc.get("models") or []:
                    if isinstance(m, dict) and (
                        m.get("name") == default_agent or not local_llm["endpoint"]
                    ):
                        local_llm["endpoint"] = str(m.get("endpoint") or "")
                        local_llm["model"] = str(m.get("model") or "")
                        if m.get("name") == default_agent:
                            break
        except ValueError:
            pass

    native_bin = resolve_aimee_native_bin(native_bin_arg, prefix)
    native_cfg_path = native_root / "config.json"
    native_connected = False
    native_endpoint = ""
    native_thinclient_home = ""
    native_transport = ""
    if native_cfg_path.is_file() and not native_cfg_path.is_symlink():
        try:
            cfg = json.loads(native_cfg_path.read_text(encoding="utf-8", errors="replace"))
            if isinstance(cfg, dict):
                native_endpoint = str(cfg.get("endpoint") or "")
                native_thinclient_home = str(cfg.get("thinclient_home") or "")
                if native_endpoint.startswith("unix:"):
                    native_connected = True
                    native_transport = "unix"
                elif native_endpoint and native_thinclient_home:
                    native_connected = True
                    native_transport = "mtls"
        except ValueError:
            pass

    svc_state = "unknown"
    if shutil.which("systemctl"):
        try:
            proc = subprocess.run(
                ["systemctl", "is-active", native_service],
                capture_output=True,
                text=True,
                timeout=3.0,
                check=False,
            )
            svc_state = (proc.stdout or proc.stderr or "inactive").strip() or "inactive"
        except (OSError, subprocess.TimeoutExpired):
            svc_state = "unknown"

    aimee_native = {
        "installed": native_bin is not None,
        "binary_path": str(native_bin) if native_bin else "",
        "version": _probe_binary_version(native_bin),
        "root_dir": str(native_root),
        "connected": native_connected,
        "transport": native_transport,
        "endpoint": native_endpoint,
        "thinclient_home": native_thinclient_home,
        "service": native_service,
        "service_state": svc_state,
    }
    return {
        "thin_client": thin_client,
        "local_llm": local_llm,
        "aimee_native": aimee_native,
    }


def _cmd_configure(args: argparse.Namespace) -> int:
    aimee_home = Path(args.home)
    env_file = Path(args.env_file) if args.env_file else None
    prefix = Path(args.prefix)
    aimee_home.mkdir(parents=True, exist_ok=True)
    _chown_path(aimee_home, f"{args.server_user}:{args.server_user}")

    yaml_written = sync_aimee_yaml(
        aimee_home,
        api_port=args.api_port,
        http_port=args.http_port,
        owner=f"{args.server_user}:{args.server_user}",
        overwrite=args.overwrite_yaml,
        preserve_ports=bool(args.boot_sync),
    )

    endpoint = discover_local_llm(
        llm_url=args.llm_url,
        llm_model=args.llm_model,
        provider_name=args.llm_provider_name,
        engine_hint=args.native_engine or "radiance",
        radiance_config=Path(args.radiance_config),
        probe_live=not args.no_probe,
        probe_common_ports=not args.no_probe,
    )
    models_written = False
    if endpoint is not None:
        models_written = sync_models_json(
            aimee_home / "models.json",
            endpoint,
            owner=f"{args.server_user}:{args.server_user}",
        )

    existing_env = read_env_map(env_file) if env_file and env_file.is_file() else {}
    qdrant_url = args.qdrant_url or existing_env.get("AIMEE_QDRANT_URL", "")
    embedder_url = args.embedder_url or existing_env.get("EMBEDDER_URL", "")
    if not args.no_probe and not args.boot_sync:
        if not qdrant_url:
            qdrant_url = probe_local_qdrant()
        if not embedder_url:
            embedder_url = probe_local_embedder()

    synth_ep = args.synthesis_endpoint or existing_env.get("SYNTHESIS_ENDPOINT", "")
    synth_model = args.synthesis_model or existing_env.get("SYNTHESIS_MODEL", "")
    if endpoint is not None:
        if not synth_ep:
            synth_ep = f"http://{endpoint.host}:{endpoint.port}"
        if not synth_model:
            synth_model = endpoint.default_model

    env_written = False
    if env_file is not None and not args.boot_sync:
        updates: dict[str, str] = {}
        if endpoint is not None:
            updates["AIMEE_DEFAULT_PROVIDER"] = endpoint.provider_name
            updates["AIMEE_LOCAL_LLM_URL"] = endpoint.base_url
            updates["AIMEE_LOCAL_LLM_MODEL"] = endpoint.default_model
        if qdrant_url:
            updates["AIMEE_QDRANT_URL"] = qdrant_url
        if embedder_url:
            updates["EMBEDDER_URL"] = embedder_url
        if synth_ep:
            updates["SYNTHESIS_ENDPOINT"] = synth_ep
        if synth_model:
            updates["SYNTHESIS_MODEL"] = synth_model
        if embedder_url and synth_ep and synth_model:
            updates["AIMEE_MEMORY_TYPED_FACTS"] = "on"
        if updates:
            prev_text = env_file.read_text(encoding="utf-8", errors="replace") if env_file.is_file() else ""
            env_written = _atomic_write_text(env_file, merge_env_file(prev_text, updates), mode=0o640)

    enroll_result: dict[str, Any] = {"skipped": True}
    operator_enroll_result: dict[str, Any] = {"skipped": True}
    native_result: dict[str, Any] = {"skipped": True}

    if not args.boot_sync:
        cli_bin = Path(args.cli_bin) if args.cli_bin else (prefix / "bin" / "aimee")
        native_bin = resolve_aimee_native_bin(args.aimee_native_bin, prefix)

        # Grant operator user direct local UDS access via server group (zero HTTPS/mTLS on same box).
        if args.operator_user:
            if _ensure_user_in_group(args.operator_user, args.server_user):
                operator_enroll_result = {
                    "ok": True,
                    "transport": "unix",
                    "socket": str(aimee_home / "aimee-http.sock"),
                    "group": args.server_user,
                }
            else:
                operator_enroll_result = {
                    "ok": True,
                    "transport": "unix",
                    "socket": str(aimee_home / "aimee-http.sock"),
                    "note": "ensure operator user is in group " + args.server_user,
                }

        # On the same host, embedded thin client + UDS-capable aimee-native talk directly over
        # unix:<home>/aimee-http.sock with zero HTTPS/TLS/mTLS. Only fall back to local mTLS
        # enrollment when an older pre-UDS aimee-native binary requires remote.conf/mTLS or
        # --force-enroll is explicitly requested.
        native_uses_uds = native_bin is not None and _native_supports_embedded_uds(native_bin)
        need_local_mtls = bool(
            args.enroll_local
            and args.profile_dir
            and (args.force_enroll or (native_bin is not None and not native_uses_uds))
        )
        if need_local_mtls:
            enroll_result = auto_enroll_local_client(
                aimee_home=aimee_home,
                profile_dir=Path(args.profile_dir),
                cli_bin=cli_bin,
                api_port=args.api_port,
                profile_owner=args.profile_owner or None,
                server_user=args.server_user,
                wait_seconds=args.wait_seconds,
                force=args.force_enroll,
            )
        elif args.enroll_local:
            enroll_result = {
                "ok": True,
                "transport": "unix",
                "socket": str(aimee_home / "aimee-http.sock"),
                "mtls_skipped_same_host": True,
            }

        if not args.no_aimee_native and args.profile_dir:
            native_result = configure_aimee_native(
                native_bin=native_bin,
                native_root=Path(args.aimee_native_root),
                profile_dir=Path(args.profile_dir),
                aimee_home=aimee_home,
                server_user=args.server_user,
                profile_owner=args.profile_owner or None,
                native_env_file=Path(args.native_env_file) if args.native_env_file else None,
                smoothllm=args.smoothllm,
                prefer_local_uds=True,
                endpoint=endpoint,
                native_engine=args.native_engine,
                native_listen=args.native_listen,
                native_model=args.native_model,
                native_store=args.native_store,
                native_limit_tokens=args.native_limit_tokens,
                native_budget_tokens=args.native_budget_tokens,
                native_tools=not args.no_native_tools,
                wait_seconds=args.wait_seconds,
            )

    summary = {
        "ok": True,
        "boot_sync": bool(args.boot_sync),
        "yaml_written": yaml_written,
        "models_written": models_written,
        "env_written": env_written,
        "llm": endpoint.to_dict() if endpoint else None,
        "qdrant_url": qdrant_url,
        "embedder_url": embedder_url,
        "enrollment": enroll_result,
        "operator_enrollment": operator_enroll_result,
        "aimee_native": native_result,
    }
    if args.json:
        print(json.dumps(summary))
    return 0


def _cmd_enroll_local(args: argparse.Namespace) -> int:
    cli_bin = Path(args.cli_bin) if args.cli_bin else (Path(args.prefix) / "bin" / "aimee")
    res = auto_enroll_local_client(
        aimee_home=Path(args.home),
        profile_dir=Path(args.profile_dir),
        cli_bin=cli_bin,
        api_port=args.api_port,
        profile_owner=args.profile_owner or None,
        server_user=args.server_user,
        wait_seconds=args.wait_seconds,
        force=args.force_enroll,
    )
    if args.json:
        print(json.dumps(res))
    elif not res.get("ok"):
        print(f"aimee-embedded-configure: {res.get('error', 'enrollment failed')}", file=sys.stderr)
    return 0 if res.get("ok") else 1


def _cmd_configure_native(args: argparse.Namespace) -> int:
    prefix = Path(args.prefix)
    native_bin = resolve_aimee_native_bin(args.aimee_native_bin, prefix)
    endpoint = discover_local_llm(
        llm_url=args.llm_url,
        llm_model=args.llm_model,
        engine_hint=args.native_engine or "radiance",
        radiance_config=Path(args.radiance_config),
        probe_live=not args.no_probe,
        probe_common_ports=not args.no_probe,
    )
    res = configure_aimee_native(
        native_bin=native_bin,
        native_root=Path(args.aimee_native_root),
        profile_dir=Path(args.profile_dir),
        aimee_home=Path(args.home),
        server_user=args.server_user,
        profile_owner=args.profile_owner or None,
        native_env_file=Path(args.native_env_file) if args.native_env_file else None,
        smoothllm=args.smoothllm,
        prefer_local_uds=not args.prefer_mtls,
        endpoint=endpoint,
        native_engine=args.native_engine,
        native_listen=args.native_listen,
        native_model=args.native_model,
        native_store=args.native_store,
        native_limit_tokens=args.native_limit_tokens,
        native_budget_tokens=args.native_budget_tokens,
        native_tools=not args.no_native_tools,
    )
    if args.json:
        print(json.dumps(res))
    return 0 if res.get("ok") else 1


def _cmd_inspect(args: argparse.Namespace) -> int:
    res = inspect_embedded_extras(
        prefix=Path(args.prefix),
        aimee_home=Path(args.home),
        native_root=Path(args.aimee_native_root),
        native_bin_arg=args.aimee_native_bin,
        native_service=args.native_service,
    )
    print(json.dumps(res))
    return 0


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description="Auto-configure aimee-embedded, thin client, and aimee-native")
    sub = p.add_subparsers(dest="subcmd")

    def add_common(sp: argparse.ArgumentParser) -> None:
        sp.add_argument("--prefix", default="/usr/local")
        sp.add_argument("--home", default=str(DEFAULT_AIMEE_HOME))
        sp.add_argument("--server-user", default="aimee")
        sp.add_argument("--api-port", type=int, default=DEFAULT_API_PORT)
        sp.add_argument("--http-port", type=int, default=DEFAULT_HTTP_PORT)
        sp.add_argument("--profile-dir", default="")
        sp.add_argument("--profile-owner", default="")
        sp.add_argument("--cli-bin", default="")
        sp.add_argument("--aimee-native-bin", default="")
        sp.add_argument("--aimee-native-root", default=str(DEFAULT_NATIVE_ROOT))
        sp.add_argument("--native-env-file", default=str(DEFAULT_NATIVE_ENV_FILE))
        sp.add_argument("--native-engine", default="")
        sp.add_argument("--native-listen", default=DEFAULT_NATIVE_LISTEN)
        sp.add_argument("--native-model", default="")
        sp.add_argument("--native-store", default=DEFAULT_NATIVE_STORE)
        sp.add_argument("--native-limit-tokens", type=int, default=DEFAULT_NATIVE_LIMIT_TOKENS)
        sp.add_argument("--native-budget-tokens", type=int, default=DEFAULT_NATIVE_BUDGET_TOKENS)
        sp.add_argument("--no-native-tools", action="store_true")
        sp.add_argument("--smoothllm", action="store_true")
        sp.add_argument("--llm-url", default="")
        sp.add_argument("--llm-model", default="")
        sp.add_argument("--llm-provider-name", default="")
        sp.add_argument("--radiance-config", default=str(DEFAULT_RADIANCE_CONFIG))
        sp.add_argument("--no-probe", action="store_true")
        sp.add_argument("--wait-seconds", type=float, default=30.0)
        sp.add_argument("--force-enroll", action="store_true")
        sp.add_argument("--json", action="store_true")

    cfg = sub.add_parser("configure", help="Run full embedded auto-configuration")
    add_common(cfg)
    cfg.add_argument("--env-file", default=str(DEFAULT_ENV_FILE))
    cfg.add_argument("--qdrant-url", default="")
    cfg.add_argument("--embedder-url", default="")
    cfg.add_argument("--synthesis-endpoint", default="")
    cfg.add_argument("--synthesis-model", default="")
    cfg.add_argument("--overwrite-yaml", action="store_true")
    cfg.add_argument("--boot-sync", action="store_true")
    cfg.add_argument("--enroll-local", action="store_true")
    cfg.add_argument("--operator-user", default="")
    cfg.add_argument("--no-aimee-native", action="store_true")
    cfg.set_defaults(func=_cmd_configure)

    enr = sub.add_parser("enroll-local", help="Enroll local thin-client mTLS profile via UDS")
    add_common(enr)
    enr.set_defaults(func=_cmd_enroll_local)

    nat = sub.add_parser("configure-native", help="Connect and configure aimee-native")
    add_common(nat)
    nat.add_argument("--prefer-mtls", action="store_true", help="Prefer remote mTLS profile over local UDS")
    nat.set_defaults(func=_cmd_configure_native)

    ins = sub.add_parser("inspect", help="Emit JSON status of thin client, local LLM, and aimee-native")
    add_common(ins)
    ins.add_argument("--native-service", default="aimee-native.service")
    ins.set_defaults(func=_cmd_inspect)

    return p


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    raw = list(sys.argv[1:] if argv is None else argv)
    if not raw or raw[0].startswith("-"):
        raw = ["configure", *raw]
    args = parser.parse_args(raw)
    return int(args.func(args))


if __name__ == "__main__":
    raise SystemExit(main())
