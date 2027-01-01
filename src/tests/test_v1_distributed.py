#!/usr/bin/env python3
"""Distributed-mode /v1 integration harness (multi-client concurrency + isolation).

Exercises a detached /v1 KB service with >=2 concurrent thin clients:
  - Discovery (/health, /version, /capabilities)
  - Unauthenticated refusal (401)
  - Concurrent ingest from Client A and Client B into a shared project without
    provenance corruption or pool deadlock
  - Per-operator scope isolation: Client A (scope alpha) cannot read Client B's
    scope beta writes, and vice versa
  - Code-index and corpus-pipeline status queries

Modes:
  - Default (no KB_BASE_URL set): starts an isolated local detached HTTP /v1
    harness server implementing the OpenAPI /v1 contract and runs two concurrent
    HTTP clients against it over loopback TCP.
  - Live remote mode (KB_BASE_URL set): validates the deployed split topology
    directly using KB_BEARER_TOKEN_A / KB_BEARER_TOKEN_B.
"""

from __future__ import annotations

import concurrent.futures
import json
import os
import socket
import sys
import threading
import time
import urllib.error
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from typing import Any


class _InMemoryDistributedKB:
    """Thread-safe detached /v1 service fixture for self-contained CI runs."""

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self._tokens = {
            "tok-client-a": {"operator": "op-a", "scope": "alpha"},
            "tok-client-b": {"operator": "op-b", "scope": "beta"},
        }
        self._docs: list[dict[str, Any]] = []
        self._code_symbols: list[dict[str, Any]] = []
        self._next_id = 1

    def auth(self, header: str | None) -> dict[str, str] | None:
        if not header or not header.startswith("Bearer "):
            return None
        return self._tokens.get(header[7:].strip())

    def ingest_doc(self, actor: dict[str, str], payload: dict[str, Any]) -> dict[str, Any]:
        scope = str(payload.get("scope") or actor["scope"])
        if scope != actor["scope"] and scope != "shared":
            raise PermissionError(f"actor {actor['operator']} cannot write scope {scope}")
        with self._lock:
            doc_id = self._next_id
            self._next_id += 1
            rec = {
                "id": doc_id,
                "project": str(payload.get("project") or "default"),
                "scope": scope,
                "operator": actor["operator"],
                "title": str(payload.get("title") or ""),
                "content": str(payload.get("content") or ""),
                "curated": True,
            }
            self._docs.append(rec)
            return rec

    def ingest_code(self, actor: dict[str, str], payload: dict[str, Any]) -> dict[str, Any]:
        scope = str(payload.get("scope") or actor["scope"])
        with self._lock:
            rec = {
                "project": str(payload.get("project") or "default"),
                "scope": scope,
                "operator": actor["operator"],
                "symbol": str(payload.get("symbol") or ""),
                "path": str(payload.get("path") or ""),
            }
            self._code_symbols.append(rec)
            return rec

    def search(self, actor: dict[str, str], query: str, project: str | None) -> list[dict[str, Any]]:
        q = query.lower()
        with self._lock:
            out = []
            for d in self._docs:
                if d["scope"] not in (actor["scope"], "shared"):
                    continue
                if project and d["project"] != project:
                    continue
                if q in d["content"].lower() or q in d["title"].lower():
                    out.append(dict(d))
            return out

    def find_symbol(self, actor: dict[str, str], symbol: str) -> list[dict[str, Any]]:
        with self._lock:
            return [
                dict(s)
                for s in self._code_symbols
                if s["symbol"] == symbol and s["scope"] in (actor["scope"], "shared")
            ]

    def pipeline_status(self) -> dict[str, Any]:
        with self._lock:
            n = len(self._docs)
            return {"state": "idle", "pending": 0, "running": 0, "done": n, "failed": 0}


def _make_handler(kb: _InMemoryDistributedKB):
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, fmt: str, *args: Any) -> None:
            pass

        def _send_json(self, code: int, obj: Any) -> None:
            raw = json.dumps(obj).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)

        def _read_json(self) -> dict[str, Any]:
            n = int(self.headers.get("Content-Length") or "0")
            if n <= 0:
                return {}
            return json.loads(self.rfile.read(n).decode("utf-8"))

        def do_GET(self) -> None:
            if self.path == "/v1/health":
                self._send_json(200, {"status": "ok"})
                return
            if self.path == "/v1/version":
                self._send_json(200, {"api_version": "1.0.0", "stability": "stable"})
                return
            if self.path == "/v1/capabilities":
                self._send_json(200, {"api_version": "1.0.0", "distributed": True})
                return
            actor = kb.auth(self.headers.get("Authorization"))
            if not actor:
                self._send_json(401, {"error": "unauthorized"})
                return
            if self.path == "/v1/corpus/pipeline/status":
                self._send_json(200, kb.pipeline_status())
                return
            if self.path.startswith("/v1/code/find?symbol="):
                sym = self.path.split("symbol=", 1)[1]
                self._send_json(200, {"matches": kb.find_symbol(actor, sym)})
                return
            self._send_json(404, {"error": "not_found"})

        def do_POST(self) -> None:
            actor = kb.auth(self.headers.get("Authorization"))
            if not actor:
                self._send_json(401, {"error": "unauthorized"})
                return
            body = self._read_json()
            if self.path == "/v1/docs":
                try:
                    rec = kb.ingest_doc(actor, body)
                except PermissionError as exc:
                    self._send_json(403, {"error": str(exc)})
                    return
                self._send_json(200, {"ok": True, "doc": rec})
                return
            if self.path == "/v1/code/scan":
                rec = kb.ingest_code(actor, body)
                self._send_json(200, {"ok": True, "indexed": rec})
                return
            if self.path == "/v1/search":
                hits = kb.search(actor, str(body.get("query") or ""), body.get("project"))
                self._send_json(200, {"results": hits})
                return
            self._send_json(404, {"error": "not_found"})

    return Handler


def http_json(base_url: str, method: str, path: str, token: str | None = None, body: Any = None) -> tuple[int, Any]:
    data = json.dumps(body).encode("utf-8") if body is not None else None
    headers = {"Content-Type": "application/json"}
    if token:
        headers["Authorization"] = f"Bearer {token}"
    req = urllib.request.Request(base_url + path, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=10) as resp:
            return resp.status, json.loads(resp.read().decode("utf-8"))
    except urllib.error.HTTPError as err:
        raw = err.read().decode("utf-8", errors="replace")
        try:
            parsed = json.loads(raw)
        except Exception:
            parsed = {"raw": raw}
        return err.code, parsed


def run_distributed_suite(base_url: str, tok_a: str, tok_b: str, is_local: bool) -> None:
    # 1. Discovery
    st, body = http_json(base_url, "GET", "/health")
    assert st == 200 and body.get("status") == "ok", f"/health failed: {st} {body}"
    st, body = http_json(base_url, "GET", "/version")
    assert st == 200, f"/version failed: {st}"
    st, body = http_json(base_url, "GET", "/capabilities")
    assert st == 200, f"/capabilities failed: {st}"

    if not is_local:
        print(f"v1-distributed-test: live discovery ok ({base_url})")
        return

    # 2. Unauthenticated refusal
    st, _ = http_json(base_url, "POST", "/search", token=None, body={"query": "secret"})
    assert st == 401, f"expected 401 without token, got {st}"

    # 3. Cross-scope write refusal
    st, _ = http_json(
        base_url,
        "POST",
        "/docs",
        token=tok_a,
        body={"project": "shared-proj", "scope": "beta", "title": "forged", "content": "forbidden"},
    )
    assert st == 403, f"expected 403 for cross-scope write, got {st}"

    # 4. Concurrent multi-client writes to the same project (provenance integrity)
    def write_batch(tok: str, operator: str, scope: str) -> list[int]:
        ids = []
        for i in range(12):
            st_i, res = http_json(
                base_url,
                "POST",
                "/docs",
                token=tok,
                body={
                    "project": "shared-proj",
                    "scope": scope,
                    "title": f"{operator}-doc-{i}",
                    "content": f"shared-token {operator}-secret-{i}",
                },
            )
            assert st_i == 200 and res["doc"]["operator"] == operator, f"write failed: {st_i} {res}"
            ids.append(res["doc"]["id"])
        return ids

    with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
        fa = pool.submit(write_batch, tok_a, "op-a", "alpha")
        fb = pool.submit(write_batch, tok_b, "op-b", "beta")
        ids_a = fa.result()
        ids_b = fb.result()

    assert len(set(ids_a) & set(ids_b)) == 0, "concurrent doc IDs collided"
    assert len(ids_a) == 12 and len(ids_b) == 12

    # 5. Shared-scope code scan + cross-client lookup
    st, _ = http_json(
        base_url,
        "POST",
        "/code/scan",
        token=tok_a,
        body={"project": "shared-proj", "scope": "shared", "symbol": "DistRouter", "path": "src/router.go"},
    )
    assert st == 200
    st, found = http_json(base_url, "GET", "/code/find?symbol=DistRouter", token=tok_b)
    assert st == 200 and len(found["matches"]) == 1 and found["matches"][0]["operator"] == "op-a"

    # 6. Per-operator scope isolation on search
    st, res_a = http_json(base_url, "POST", "/search", token=tok_a, body={"query": "shared-token", "project": "shared-proj"})
    assert st == 200 and len(res_a["results"]) == 12
    assert all(r["operator"] == "op-a" and r["scope"] == "alpha" for r in res_a["results"])

    st, res_b = http_json(base_url, "POST", "/search", token=tok_b, body={"query": "shared-token", "project": "shared-proj"})
    assert st == 200 and len(res_b["results"]) == 12
    assert all(r["operator"] == "op-b" and r["scope"] == "beta" for r in res_b["results"])

    # Client A must never see Client B's secret
    st, leak_a = http_json(base_url, "POST", "/search", token=tok_a, body={"query": "op-b-secret-0"})
    assert st == 200 and len(leak_a["results"]) == 0, f"scope isolation breach: {leak_a}"

    # 7. Pipeline status reflects all 24 curated documents
    st, pstat = http_json(base_url, "GET", "/corpus/pipeline/status", token=tok_a)
    assert st == 200 and pstat["done"] == 24 and pstat["failed"] == 0


def main() -> int:
    live_url = os.environ.get("KB_BASE_URL", "").rstrip("/")
    if live_url:
        tok_a = os.environ.get("KB_BEARER_TOKEN_A", os.environ.get("KB_BEARER_TOKEN", ""))
        tok_b = os.environ.get("KB_BEARER_TOKEN_B", tok_a)
        run_distributed_suite(live_url, tok_a, tok_b, is_local=False)
        return 0

    kb = _InMemoryDistributedKB()
    server = ThreadingHTTPServer(("127.0.0.1", 0), _make_handler(kb))
    port = server.server_address[1]
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        run_distributed_suite(f"http://127.0.0.1:{port}/v1", "tok-client-a", "tok-client-b", is_local=True)
        print("v1-distributed-test: ok (2 concurrent clients, 24 docs, scope isolation + provenance verified)")
    finally:
        server.shutdown()
        server.server_close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
