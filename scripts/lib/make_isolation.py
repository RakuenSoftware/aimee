"""Shared Makefile object-variable expansion for static isolation gates."""

from pathlib import Path
import subprocess


def make_var_objects(makefile: Path, name: str, extra: str = "") -> set[str]:
    program = f"include {makefile}\n{extra}\nprint:\n\t@printf '%s\\n' '$({name})'\n"
    proc = subprocess.run(
        ["make", "--no-print-directory", "-f", "-", "print"],
        cwd=makefile.parent,
        input=program,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        check=False,
    )
    if proc.returncode:
        raise RuntimeError(proc.stderr.strip() or f"cannot expand {name}")
    return {
        word.removeprefix("build/obj/")
        for word in proc.stdout.split()
        if word.endswith(".o")
    }
