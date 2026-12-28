#!/usr/bin/env python3
"""Unit tests for deploy/embedded/aimee-embedded-configure.py."""

from __future__ import annotations

import http.server
import importlib.util
import json
import os
import socket
import socketserver
import stat
import tempfile
import threading
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
MODULE_PATH = REPO_ROOT / "deploy" / "embedded" / "aimee-embedded-configure.py"


def _load_module():
    spec = importlib.util.spec_from_file_location("aimee_embedded_configure", MODULE_PATH)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    import sys

    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


MOD = _load_module()


class _UnixHTTPServer(socketserver.UnixStreamServer):
    allow_reuse_address = True


class AimeeEmbeddedConfigureTests(unittest.TestCase):
    def test_discover_local_llm_live_and_radiance_yaml(self) -> None:
        class Handler(http.server.BaseHTTPRequestHandler):
            def do_GET(self) -> None:
                if self.path == "/v1/models":
                    body = json.dumps(
                        {"data": [{"id": "nemochonk-nano-95b"}, {"id": "inkling-2-mini"}]}
                    ).encode("utf-8")
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)
                else:
                    self.send_response(404)
                    self.end_headers()

            def log_message(self, format: str, *args) -> None:
                return

        srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        port = srv.server_address[1]
        t = threading.Thread(target=srv.serve_forever, daemon=True)
        t.start()
        try:
            ep = MOD.discover_local_llm(
                llm_url=f"http://127.0.0.1:{port}",
                probe_live=True,
                probe_common_ports=False,
            )
            self.assertIsNotNone(ep)
            assert ep is not None
            self.assertEqual(ep.base_url, f"http://127.0.0.1:{port}/v1")
            self.assertEqual(ep.default_model, "nemochonk-nano-95b")
            self.assertEqual(ep.models, ("nemochonk-nano-95b", "inkling-2-mini"))
            self.assertEqual(ep.source, "live_v1_models")
        finally:
            srv.shutdown()
            srv.server_close()

        with tempfile.TemporaryDirectory() as tmp:
            ry = Path(tmp) / "radiance.yaml"
            ry.write_text(
                "server:\n  port: 8123\nmodels:\n  qwen4-35b-a3b:\n    path: /m\n",
                encoding="utf-8",
            )
            ep2 = MOD.discover_local_llm(
                radiance_config=ry,
                probe_live=False,
                probe_common_ports=False,
            )
            self.assertIsNotNone(ep2)
            assert ep2 is not None
            self.assertEqual(ep2.provider_name, "smooth-radiance")
            self.assertEqual(ep2.port, 8123)
            self.assertEqual(ep2.default_model, "qwen4-35b-a3b")
            self.assertEqual(ep2.source, "radiance_yaml")

    def test_sync_aimee_yaml_and_models_json_preserve_operator_overrides(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp)
            # First write creates auto-configured aimee.yaml
            self.assertTrue(MOD.sync_aimee_yaml(home, api_port=8743))
            # Second write is idempotent no-op
            self.assertFalse(MOD.sync_aimee_yaml(home, api_port=8743))
            # Custom operator YAML is preserved
            (home / "aimee.yaml").write_text("# custom operator config\naimee: {}\n", encoding="utf-8")
            self.assertFalse(MOD.sync_aimee_yaml(home, api_port=8743))
            self.assertIn("custom operator config", (home / "aimee.yaml").read_text(encoding="utf-8"))

            # models.json preserves operator providers/models and existing default_agent
            models_path = home / "models.json"
            models_path.write_text(
                json.dumps(
                    {
                        "default_agent": "custom-claude",
                        "providers": [{"name": "custom-claude", "provider": "anthropic"}],
                        "models": [{"name": "custom-claude", "model": "claude-opus"}],
                    }
                ),
                encoding="utf-8",
            )
            ep = MOD.LlmEndpoint(
                provider_name="local-llm",
                host="127.0.0.1",
                port=8000,
                base_url="http://127.0.0.1:8000/v1",
                default_model="inkling-2-mini",
                models=("inkling-2-mini",),
                source="live_v1_models",
                engine="radiance",
            )
            self.assertTrue(MOD.sync_models_json(models_path, ep))
            doc = json.loads(models_path.read_text(encoding="utf-8"))
            self.assertEqual(doc["default_agent"], "custom-claude")
            names = [m["name"] for m in doc["models"]]
            self.assertIn("custom-claude", names)
            self.assertIn("local-llm", names)
            self.assertEqual(stat.S_IMODE(os.lstat(models_path).st_mode), 0o600)
            # Idempotent second call
            self.assertFalse(MOD.sync_models_json(models_path, ep))

    def test_auto_enroll_local_client_over_uds_and_configure_native(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            aimee_home = root / "aimee-home"
            aimee_home.mkdir()
            profile_dir = root / "client-profile"
            native_root = root / "native-root"
            native_env = root / "aimee-native.env"
            sock_path = aimee_home / "aimee-http.sock"

            minted_secret = "minted-uds-secret-token-abc1234567890"
            state = {"bearer_configured": False, "enroll_calls": 0}

            class UdsHandler(http.server.BaseHTTPRequestHandler):
                def _send(self, code: int, obj: dict) -> None:
                    raw = json.dumps(obj).encode("utf-8")
                    self.send_response(code)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Content-Length", str(len(raw)))
                    self.end_headers()
                    self.wfile.write(raw)

                def do_GET(self) -> None:
                    if self.path == "/v1/health":
                        self._send(200, {"status": "ok"})
                    elif self.path == "/v1/api/status":
                        self._send(
                            200,
                            {
                                "status": "ok",
                                "bearer_configured": state["bearer_configured"],
                            },
                        )
                    else:
                        self._send(404, {"error": "not found"})

                def do_POST(self) -> None:
                    length = int(self.headers.get("Content-Length", "0"))
                    if length > 0:
                        self.rfile.read(length)
                    if self.path == "/v1/api/enable":
                        state["bearer_configured"] = True
                        self._send(200, {"status": "ok", "enabled": True})
                    elif self.path == "/v1/api/enroll_bearer":
                        state["enroll_calls"] += 1
                        self._send(200, {"status": "ok", "bearer_token": minted_secret})
                    else:
                        self._send(404, {"error": "not found"})

                def log_message(self, format: str, *args) -> None:
                    return

            # Dummy TCP listener to simulate local mTLS port readiness
            tcp_sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            tcp_sock.bind(("127.0.0.1", 0))
            tcp_sock.listen(5)
            api_port = tcp_sock.getsockname()[1]

            uds_srv = _UnixHTTPServer(str(sock_path), UdsHandler)
            uds_thread = threading.Thread(target=uds_srv.serve_forever, daemon=True)
            uds_thread.start()

            # Mock aimee CLI verifying token arrives ONLY via stdin (never argv)
            argv_log = root / "cli-argv.log"
            cli_bin = root / "aimee"
            cli_bin.write_text(
                "#!/usr/bin/env bash\n"
                "set -euo pipefail\n"
                f'printf "%s\\n" "$*" >> "{argv_log}"\n'
                'if [[ "$1" == "remote" && "$2" == "set" && "${4:-}" == "--token-stdin" ]]; then\n'
                "  IFS= read -r tok\n"
                '  [[ -n "$tok" ]] || exit 2\n'
                '  mkdir -p "${AIMEE_HOME}/tls"\n'
                '  printf "%s\\n%s\\n" "$3" "$tok" > "${AIMEE_HOME}/remote.conf"\n'
                '  printf "CERT" > "${AIMEE_HOME}/tls/client.crt"\n'
                '  printf "KEY" > "${AIMEE_HOME}/tls/client.key"\n'
                '  printf "CA" > "${AIMEE_HOME}/remote-ca.pem"\n'
                '  chmod 0644 "${AIMEE_HOME}/remote.conf" "${AIMEE_HOME}/tls/client.crt" "${AIMEE_HOME}/tls/client.key" "${AIMEE_HOME}/remote-ca.pem"\n'
                "  exit 0\n"
                "fi\n"
                "exit 1\n",
                encoding="utf-8",
            )
            cli_bin.chmod(0o755)

            native_bin = root / "aimee-native"
            native_bin.write_text(
                "#!/usr/bin/env bash\n"
                "set -euo pipefail\n"
                'if [[ "${1:-}" == "--version" ]]; then echo "aimee-native 0.3.4"; exit 0; fi\n'
                'root=""; home=""\n'
                "while [[ $# -gt 0 ]]; do\n"
                '  case "$1" in\n'
                '    --root) root="$2"; shift 2 ;;\n'
                '    --aimee-home) home="$2"; shift 2 ;;\n'
                "    *) shift ;;\n"
                "  esac\n"
                "done\n"
                'mkdir -p "${root}"\n'
                'ep="$(head -n 1 "${home}/remote.conf")"\n'
                'printf \'{"schema":1,"endpoint":"%s","thinclient_home":"%s"}\\n\' "${ep}" "${home}" > "${root}/config.json"\n'
                'chmod 0600 "${root}/config.json"\n',
                encoding="utf-8",
            )
            native_bin.chmod(0o755)

            try:
                res = MOD.auto_enroll_local_client(
                    aimee_home=aimee_home,
                    profile_dir=profile_dir,
                    cli_bin=cli_bin,
                    api_port=api_port,
                    wait_seconds=5.0,
                )
                self.assertTrue(res["ok"], res)
                self.assertTrue(res["enrolled"])
                self.assertFalse(res["already_enrolled"])
                self.assertEqual(state["enroll_calls"], 1)
                self.assertNotIn(minted_secret, argv_log.read_text(encoding="utf-8"))
                self.assertNotIn(minted_secret, json.dumps(res))

                # Second enrollment is an idempotent no-op (does NOT mint another bearer)
                res2 = MOD.auto_enroll_local_client(
                    aimee_home=aimee_home,
                    profile_dir=profile_dir,
                    cli_bin=cli_bin,
                    api_port=api_port,
                    wait_seconds=5.0,
                )
                self.assertTrue(res2["ok"])
                self.assertTrue(res2["already_enrolled"])
                self.assertEqual(state["enroll_calls"], 1)

                # Configure aimee-native against enrolled profile (fallback for pre-UDS aimee-native)
                ep = MOD.LlmEndpoint(
                    provider_name="local-llm",
                    host="127.0.0.1",
                    port=8000,
                    base_url="http://127.0.0.1:8000/v1",
                    default_model="inkling-2-mini",
                    models=("inkling-2-mini",),
                    source="live_v1_models",
                    engine="radiance",
                )
                nres = MOD.configure_aimee_native(
                    native_bin=native_bin,
                    native_root=native_root,
                    profile_dir=profile_dir,
                    aimee_home=aimee_home,
                    native_env_file=native_env,
                    smoothllm=False,
                    endpoint=ep,
                )
                self.assertTrue(nres["ok"], nres)
                self.assertTrue(nres["connected"])
                self.assertEqual(nres["transport"], "mtls")
                self.assertTrue(nres["env_written"])
                env_txt = native_env.read_text(encoding="utf-8")
                self.assertIn("serve-radiance", env_txt)
                self.assertIn("--model inkling-2-mini", env_txt)
                self.assertIn("--native-tools", env_txt)
                cfg = json.loads((native_root / "config.json").read_text(encoding="utf-8"))
                self.assertEqual(cfg["endpoint"], f"https://127.0.0.1:{api_port}")
                self.assertEqual(cfg["thinclient_home"], str(profile_dir))

                # UDS-capable aimee-native connects directly over unix: socket with ZERO HTTPS/mTLS!
                uds_native_root = root / "uds-native-root"
                uds_native_bin = root / "aimee-native-uds"
                uds_native_bin.write_text(
                    "#!/usr/bin/env bash\n"
                    "set -euo pipefail\n"
                    'if [[ "${1:-}" == "--version" ]]; then echo "aimee-native 0.3.5"; exit 0; fi\n'
                    'if [[ "${1:-}" == "connect-embedded" && "${2:-}" == "--help" ]]; then echo "ok"; exit 0; fi\n'
                    'root=""; sock=""\n'
                    "while [[ $# -gt 0 ]]; do\n"
                    '  case "$1" in\n'
                    '    --root) root="$2"; shift 2 ;;\n'
                    '    --socket) sock="$2"; shift 2 ;;\n'
                    "    *) shift ;;\n"
                    "  esac\n"
                    "done\n"
                    'mkdir -p "${root}"\n'
                    'printf \'{"schema":1,"endpoint":"unix:%s"}\\n\' "${sock}" > "${root}/config.json"\n'
                    'chmod 0600 "${root}/config.json"\n',
                    encoding="utf-8",
                )
                uds_native_bin.chmod(0o755)
                empty_profile = root / "no-mtls-profile"
                uds_res = MOD.configure_aimee_native(
                    native_bin=uds_native_bin,
                    native_root=uds_native_root,
                    profile_dir=empty_profile,
                    aimee_home=aimee_home,
                    smoothllm=True,
                    endpoint=ep,
                )
                self.assertTrue(uds_res["ok"], uds_res)
                self.assertTrue(uds_res["connected"])
                self.assertEqual(uds_res["transport"], "unix")
                uds_cfg = json.loads((uds_native_root / "config.json").read_text(encoding="utf-8"))
                self.assertEqual(uds_cfg["endpoint"], f"unix:{sock_path}")

                # inspect_embedded_extras reports direct UDS connection and multicall symlink
                fake_prefix = root / "fake-prefix"
                (fake_prefix / "bin").mkdir(parents=True)
                emb_bin = fake_prefix / "bin" / "aimee-embedded"
                emb_bin.write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
                emb_bin.chmod(0o755)
                (fake_prefix / "bin" / "aimee").symlink_to("aimee-embedded")
                insp = MOD.inspect_embedded_extras(
                    prefix=fake_prefix,
                    aimee_home=aimee_home,
                    native_root=uds_native_root,
                    native_bin_arg=str(uds_native_bin),
                )
                self.assertTrue(insp["thin_client"]["embedded_binary_installed"])
                self.assertTrue(insp["thin_client"]["embedded_multicall"])
                self.assertEqual(insp["thin_client"]["local_transport"], f"unix:{sock_path}")
                self.assertTrue(insp["aimee_native"]["connected"])
                self.assertEqual(insp["aimee_native"]["transport"], "unix")
                self.assertEqual(insp["aimee_native"]["endpoint"], f"unix:{sock_path}")

                # SmoothLLM mode does NOT write standalone /etc/default/aimee-native
                smooth_env = root / "should-not-exist.env"
                nres_smooth = MOD.configure_aimee_native(
                    native_bin=native_bin,
                    native_root=native_root,
                    profile_dir=profile_dir,
                    aimee_home=aimee_home,
                    native_env_file=smooth_env,
                    smoothllm=True,
                    endpoint=ep,
                )
                self.assertTrue(nres_smooth["connected"])
                self.assertFalse(smooth_env.exists())

                # boot-sync must preserve custom http_port/tls_port in auto-generated aimee.yaml
                MOD.sync_aimee_yaml(aimee_home, api_port=9443, http_port=9440, owner="root:root", overwrite=True)
                changed = MOD.sync_aimee_yaml(aimee_home, api_port=8743, http_port=8740, owner="root:root", preserve_ports=True)
                self.assertFalse(changed)
                yaml_txt = (aimee_home / "aimee.yaml").read_text(encoding="utf-8")
                self.assertIn("tls_port: 9443", yaml_txt)
                self.assertIn("http_port: 9440", yaml_txt)
            finally:
                uds_srv.shutdown()
                uds_srv.server_close()
                tcp_sock.close()


if __name__ == "__main__":
    unittest.main()
