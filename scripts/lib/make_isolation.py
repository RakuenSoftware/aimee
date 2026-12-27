"""Shared Makefile variable expansion for static isolation gates."""

from __future__ import annotations

from collections.abc import Iterable
from pathlib import Path
import subprocess

_MARK = "__AIMEE_MAKE_VAR__"


def make_vars(makefile: Path, names: Iterable[str], extra: str = "") -> dict[str, str]:
    var_names = list(names)
    if not var_names:
        return {}
    lines = [f"include {makefile}"]
    if extra:
        lines.append(extra)
    lines.append("print:")
    for name in var_names:
        lines.append(f"\t@printf '{_MARK}%s=%s\\n' '{name}' '$({name})'")
    program = "\n".join(lines) + "\n"
    proc = subprocess.run(
        ["make", "--no-print-directory", "OURO_RING_DRY_RUN=1", "-f", "-", "print"],
        cwd=makefile.parent,
        input=program,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        check=False,
    )
    if proc.returncode:
        raise RuntimeError(proc.stderr.strip() or f"cannot expand {', '.join(var_names)}")
    result: dict[str, str] = {name: "" for name in var_names}
    for line in proc.stdout.splitlines():
        idx = line.find(_MARK)
        if idx < 0:
            continue
        payload = line[idx + len(_MARK) :]
        key, sep, val = payload.partition("=")
        if sep and key in result:
            result[key] = val.strip()
    return result


def make_vars_objects(makefile: Path, names: Iterable[str], extra: str = "") -> dict[str, set[str]]:
    values = make_vars(makefile, names, extra=extra)
    return {
        name: {
            word.removeprefix("build/obj/")
            for word in value.split()
            if word.endswith(".o")
        }
        for name, value in values.items()
    }


def make_var_objects(makefile: Path, name: str, extra: str = "") -> set[str]:
    return make_vars_objects(makefile, (name,), extra=extra)[name]
