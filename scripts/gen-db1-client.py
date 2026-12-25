#!/usr/bin/env python3
"""Generate or verify typed C DB1 bus clients from server-go/modules/aimee/operations.json.

Replaces the lost catalog-to-C code generator for standard DB1 families whose
operations follow the flat db1-fields-v2 wire contract. Run with `--check` to
verify that the managed `src/db1_client/<family>.c` files match the catalog
byte-for-byte, or `--write` to regenerate them after updating operations.json.
"""

from __future__ import annotations

import argparse
import difflib
import json
import sys
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[1]
CATALOG = ROOT / "server-go" / "modules" / "aimee" / "operations.json"
CLIENT_DIR = ROOT / "src" / "db1_client"

# Per-family header includes and special C return-type overrides that live in
# the handwritten C headers rather than the wire catalog.
FAMILY_CONFIG: dict[str, dict[str, Any]] = {
    "git_ownership": {
        "headers": ["db1_client/git_ownership.h"],
        "label": "git ownership",
        "timeout_ms": 2000,
    },
    "jti_replay": {
        "headers": ["server_identity_jti.h", "server_management_jti.h"],
        "label": "jti replay",
        "timeout_ms": 2000,
        "return_types": {
            "identity_jti_consume": "server_identity_jti_result_t",
            "management_jti_consume": "server_management_jti_result_t",
        },
    },
    "mgmt_jwks": {
        "headers": ["mgmt_jwks_cache.h"],
        "label": "mgmt jwks",
        "timeout_ms": 2000,
    },
    "mgmt_nonce": {
        "headers": ["mgmt_nonce.h"],
        "label": "mgmt nonce",
        "timeout_ms": 2000,
    },
}

MANAGED_FAMILIES = tuple(sorted(FAMILY_CONFIG))


def flatten_fields(fields: list[dict[str, Any]], prefix: str = "") -> list[tuple[str, dict[str, Any]]]:
    """Flatten nested struct fields into (c_member_path, field_spec) pairs."""
    out: list[tuple[str, dict[str, Any]]] = []
    for f in fields:
        path = f"{prefix}.{f['name']}" if prefix else f["name"]
        if f.get("type") == "struct":
            out.extend(flatten_fields(f["fields"], path))
        else:
            out.append((path, f))
    return out


def c_scalar_type(wire_type: str) -> str:
    if wire_type == "int64":
        return "int64_t"
    if wire_type == "int":
        return "int"
    if wire_type == "double":
        return "double"
    return "const char *"


def op_uses_write_result(op: dict[str, Any]) -> bool:
    return len(op.get("reply", {}).get("fields", [])) == 0


def op_uses_read_result(op: dict[str, Any]) -> bool:
    reply = op.get("reply", {})
    rfields = reply.get("fields", [])
    return (
        not reply.get("struct")
        and not reply.get("scalars")
        and len(rfields) == 1
        and rfields[0].get("type") == "text"
        and "missing" in op.get("results", [])
    )


def render_operation(op: dict[str, Any], fam_cfg: dict[str, Any]) -> str:
    c_name = op["c_name"]
    c_params: list[str] = op.get("c_params", [])
    op_const = f"AIMEE_DB1_OP_{op['name'].upper()}"
    req = op.get("request", {})
    reply = op.get("reply", {})
    req_fields = req.get("fields", [])
    reply_fields = reply.get("fields", [])
    c_returns = op.get("c_returns")
    ret_override = fam_cfg.get("return_types", {}).get(op["name"])
    ret_type = ret_override or "int"

    lines: list[str] = []
    params_sig: list[str] = []
    guards: list[str] = []
    arg_decls: list[str] = []
    field_exprs: list[str] = []

    req_struct = req.get("struct")
    if req_struct:
        p = c_params[0] if c_params else "in"
        params_sig.append(f"const {req_struct} *{p}")
        guards.append(f"!{p}")
        flat = flatten_fields(req_fields)
        for idx, (member, fspec) in enumerate(flat):
            ftype = fspec["type"]
            expr = f"{p}->{member}"
            if ftype == "int64":
                arg_decls.append(f"   char arg{idx}[32];")
                arg_decls.append(f'   snprintf(arg{idx}, sizeof arg{idx}, "%lld", (long long){expr});')
                field_exprs.append(f"arg{idx}")
            elif ftype == "int":
                arg_decls.append(f"   char arg{idx}[32];")
                arg_decls.append(f'   snprintf(arg{idx}, sizeof arg{idx}, "%d", {expr});')
                field_exprs.append(f"arg{idx}")
            else:
                if "." in member:
                    field_exprs.append(f'{expr} ? {expr} : ""')
                else:
                    field_exprs.append(expr)
        used_params = 1
    else:
        for idx, fspec in enumerate(req_fields):
            pname = c_params[idx]
            ftype = fspec["type"]
            if ftype == "text":
                params_sig.append(f"const char *{pname}")
                if fspec.get("required"):
                    guards.append(f"!{pname}")
                    guards.append(f"!{pname}[0]")
                field_exprs.append(pname)
            elif ftype == "int64":
                params_sig.append(f"int64_t {pname}")
                arg_decls.append(f"   char arg{idx}[32];")
                arg_decls.append(f'   snprintf(arg{idx}, sizeof arg{idx}, "%lld", (long long){pname});')
                field_exprs.append(f"arg{idx}")
            elif ftype == "int":
                params_sig.append(f"int {pname}")
                arg_decls.append(f"   char arg{idx}[32];")
                arg_decls.append(f'   snprintf(arg{idx}, sizeof arg{idx}, "%d", {pname});')
                field_exprs.append(f"arg{idx}")
        used_params = len(req_fields)

    rem_params = c_params[used_params:]
    reply_struct = reply.get("struct")
    if reply_struct:
        out_name = rem_params[0] if rem_params else reply.get("out", "out")
        params_sig.append(f"{reply_struct} *{out_name}")
        guards.append(f"!{out_name}")
    elif reply.get("scalars"):
        for pname, rspec in zip(rem_params, reply_fields):
            params_sig.append(f"{c_scalar_type(rspec['type'])} *{pname}")
            guards.append(f"!{pname}")
    elif op_uses_read_result(op):
        out_buf, out_len = rem_params[0], rem_params[1]
        params_sig.append(f"char *{out_buf}")
        params_sig.append(f"size_t {out_len}")
        guards.append(f"!{out_buf}")
        guards.append(f"{out_len} == 0")

    lines.append(f"{ret_type} {c_name}({', '.join(params_sig)})")
    lines.append("{")
    if guards:
        lines.append(f"   if ({' || '.join(guards)})")
        lines.append("      return -1;")
    lines.extend(arg_decls)
    if field_exprs:
        lines.append(f"   const char *fields[] = {{{', '.join(field_exprs)}}};")
    else:
        lines.append("   const char *const *fields = NULL;")

    if op_uses_write_result(op):
        lines.append(f"   return write_result(db1_call(&family, {op_const}, fields, {len(field_exprs)}, NULL, NULL, 0, NULL));")
        lines.append("}")
        return "\n".join(lines)

    if op_uses_read_result(op):
        out_buf, out_len = rem_params[0], rem_params[1]
        lines.append(f"   char *const values[] = {{{out_buf}}};")
        lines.append(f"   const size_t caps[] = {{{out_len}}};")
        lines.append(f"   int wire_status = db1_call(&family, {op_const}, fields, {len(field_exprs)}, values, caps, 1, NULL);")
        lines.append(f"   return read_result(wire_status, {out_buf});")
        lines.append("}")
        return "\n".join(lines)

    if reply_struct:
        out_name = rem_params[0] if rem_params else reply.get("out", "out")
        flat_r = flatten_fields(reply_fields)
        val_exprs: list[str] = []
        cap_exprs: list[str] = []
        assigns: list[str] = []
        for idx, (member, rspec) in enumerate(flat_r):
            rtype = rspec["type"]
            if rtype in ("int64", "int"):
                lines.append(f"   char slot{idx}[32];")
                val_exprs.append(f"slot{idx}")
                cap_exprs.append(f"sizeof slot{idx}")
                cast = "(int64_t)strtoll" if rtype == "int64" else "(int)strtol"
                assigns.append(f"   {out_name}->{member} = {cast}(slot{idx}, NULL, 10);")
            else:
                val_exprs.append(f"{out_name}->{member}")
                cap_exprs.append(f"sizeof {out_name}->{member}")
        lines.append(f"   memset({out_name}, 0, sizeof *{out_name});")
        lines.append(f"   char *const values[] = {{{', '.join(val_exprs)}}};")
        lines.append(f"   const size_t caps[] = {{{', '.join(cap_exprs)}}};")
        lines.append(f"   int wire_status = db1_call(&family, {op_const}, fields, {len(field_exprs)}, values, caps, {len(flat_r)}, NULL);")
        lines.append("   if (wire_status != (int)AIMEE_DB1_STATUS_OK)")
        lines.append("   {")
        if c_returns == "found":
            lines.append("      return wire_status == (int)AIMEE_DB1_STATUS_MISSING ? 0 : -1;")
        else:
            lines.append("      return -1;")
        lines.append("   }")
        lines.extend(assigns)
        lines.append(f"   return {1 if c_returns == 'found' else 0};")
        lines.append("}")
        return "\n".join(lines)

    if reply.get("scalars"):
        val_exprs = []
        cap_exprs = []
        assigns = []
        for idx, (pname, rspec) in enumerate(zip(rem_params, reply_fields)):
            lines.append(f"   char slot{idx}[32];")
            val_exprs.append(f"slot{idx}")
            cap_exprs.append(f"sizeof slot{idx}")
            cast = "(int64_t)strtoll" if rspec["type"] == "int64" else "(int)strtol"
            assigns.append(f"   *{pname} = {cast}(slot{idx}, NULL, 10);")
        lines.append(f"   char *const values[] = {{{', '.join(val_exprs)}}};")
        lines.append(f"   const size_t caps[] = {{{', '.join(cap_exprs)}}};")
        lines.append(f"   int wire_status = db1_call(&family, {op_const}, fields, {len(field_exprs)}, values, caps, {len(reply_fields)}, NULL);")
        lines.append("   if (wire_status != (int)AIMEE_DB1_STATUS_OK)")
        lines.append("   {")
        if c_returns == "found":
            lines.append("      return wire_status == (int)AIMEE_DB1_STATUS_MISSING ? 0 : -1;")
        else:
            lines.append("      return -1;")
        lines.append("   }")
        lines.extend(assigns)
        lines.append(f"   return {1 if c_returns == 'found' else 0};")
        lines.append("}")
        return "\n".join(lines)

    # Single scalar return value (e.g. c_returns == "int64" with one reply cell)
    lines.append("   char slot0[32];")
    lines.append("   char *const values[] = {slot0};")
    lines.append("   const size_t caps[] = {sizeof slot0};")
    lines.append(f"   int wire_status = db1_call(&family, {op_const}, fields, {len(field_exprs)}, values, caps, 1, NULL);")
    lines.append("   if (wire_status != (int)AIMEE_DB1_STATUS_OK)")
    lines.append("      return -1;")
    lines.append(f"   return ({ret_type})strtoll(slot0, NULL, 10);")
    lines.append("}")
    return "\n".join(lines)


def render_family(family: str, operations: list[dict[str, Any]]) -> str:
    fam_cfg = FAMILY_CONFIG[family]
    upper = family.upper()
    has_write = any(op_uses_write_result(op) for op in operations)
    has_read = any(op_uses_read_result(op) for op in operations)

    parts: list[str] = [
        f"/* {family}.c: typed DB1 operations over the shared bus transport.",
        " * Wire operations are owned by server-go/modules/aimee/operations.json. */",
        "/* clang-format off */",
    ]
    for hdr in fam_cfg["headers"]:
        parts.append(f'#include "{hdr}"')
    parts.extend([
        "",
        '#include "db1_module_api.h"',
        '#include "transport.h"',
        "",
        "#include <aimee/audit/obs_bus.h>",
        "#include <ouroboros/module_client.h>",
        "#include <ouroboros/module_protocol.h>",
        '#include "log.h"',
        '#include "module_json_call.h"',
        "",
        "#include <stdint.h>",
        "#include <stdio.h>",
        "#include <stdlib.h>",
        "#include <string.h>",
        "",
        "",
        (
            f'static db1_family_t family = {{"db1.{family}", "{fam_cfg["label"]}", '
            f"AIMEE_DB1_EVENT_{upper}, AIMEE_DB1_STAGE_{upper}, {fam_cfg['timeout_ms']}, 0}};"
        ),
        "",
    ])
    if has_write:
        parts.extend([
            "",
            "/* A write answers 0 or -1; the store either took it or it did not. */",
            "static int write_result(int status)",
            "{",
            "   return status == (int)AIMEE_DB1_STATUS_OK ? 0 : -1;",
            "}",
        ])
    if has_read:
        parts.extend([
            "",
            "/* A read answers found(1) / not-found(0) / error(-1), which is what the direct",
            "   implementation returns and what its callers already branch on. */",
            "static int read_result(int status, const char *value_out)",
            "{",
            "   if (status == (int)AIMEE_DB1_STATUS_OK)",
            "      return (value_out && value_out[0]) ? 1 : 0;",
            "   if (status == (int)AIMEE_DB1_STATUS_MISSING)",
            "      return 0;",
            "   return -1;",
            "}",
        ])
    if has_write and not has_read:
        parts.append("")
    if not has_write and not has_read:
        parts.append("")
    parts.append("")
    parts.append("\n\n".join(render_operation(op, fam_cfg) for op in operations))
    parts.extend(["", "/* clang-format on */", ""])
    return "\n".join(parts)


def load_family_ops(catalog_path: Path) -> dict[str, list[dict[str, Any]]]:
    doc = json.loads(catalog_path.read_text(encoding="utf-8"))
    by_family: dict[str, list[dict[str, Any]]] = {}
    for op in doc["operations"]:
        by_family.setdefault(op["family"], []).append(op)
    for ops in by_family.values():
        ops.sort(key=lambda o: o["id"])
    return by_family


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="verify committed C files match generated output")
    parser.add_argument("--write", action="store_true", help="regenerate managed C files in src/db1_client/")
    parser.add_argument("--family", action="append", choices=MANAGED_FAMILIES, help="limit to specific family")
    args = parser.parse_args(argv)

    if not args.check and not args.write:
        args.check = True

    by_family = load_family_ops(CATALOG)
    selected = tuple(args.family) if args.family else MANAGED_FAMILIES
    drifted = 0
    for fam in selected:
        generated = render_family(fam, by_family[fam])
        target = CLIENT_DIR / f"{fam}.c"
        if args.write:
            target.write_text(generated, encoding="utf-8")
            print(f"gen-db1-client: wrote {target.relative_to(ROOT)}")
            continue
        existing = target.read_text(encoding="utf-8") if target.exists() else ""
        if existing != generated:
            drifted += 1
            diff = difflib.unified_diff(
                existing.splitlines(keepends=True),
                generated.splitlines(keepends=True),
                fromfile=str(target.relative_to(ROOT)),
                tofile=f"generated/{fam}.c",
            )
            sys.stderr.writelines(diff)
    if args.check:
        if drifted:
            print(f"gen-db1-client: {drifted} family file(s) out of sync with {CATALOG.relative_to(ROOT)}", file=sys.stderr)
            return 1
        print(f"gen-db1-client: ok ({len(selected)} managed families match {CATALOG.relative_to(ROOT)})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
