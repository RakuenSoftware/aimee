#!/usr/bin/env python3
"""Validate an S1 provider probe from a descendant release checkout.

The frozen S1 probe records the complete ``src`` tree used for the paired
study.  A PR merge checkout can legitimately contain later, unrelated source
files from its base branch.  This validator keeps the evidence pin immutable
while proving that every semantic-context file is byte-identical to the
candidate and that the real-provider observations satisfy the frozen gate.
Shared build manifests admit the exact independent integrations reviewed below
or an unchanged compiler/linker plan for the frozen provider probe.
"""

from __future__ import annotations

import argparse
import json
import math
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from typing import Any

# The ring's include flag, relative or absolute, for any installation under the
# build tree's deps/ouroboros-ring.
RING_INCLUDE_FLAG = re.compile(r"-I\S*deps/ouroboros-ring/\S*")


ROOT = Path(__file__).resolve().parents[2]
CANDIDATE_BASE = "cccb1490560810a3da92691f381f9ab59040bb7c"

# This is the complete tracked src/ surface changed by the semantic-context
# candidate relative to its testing base.  Keep it explicit: widening or
# narrowing the release lineage boundary must be reviewable in the PR diff.
PROTECTED_PATHS = (
    "src/Makefile",
    "src/modules/lsp/lsp.h",
    "src/modules/lsp/lsp_context.c",
    "src/modules/lsp/lsp_context.h",
    "src/modules/lsp/lsp_manager.c",
    "src/modules/protocols/mcp/mcp_tools.c",
    "src/modules/protocols/mcp/mcp_tools_extended.c",
    "src/posix/platform_ipc.c",
    "src/server/server_mcp_call_table.c",
    "src/tests/Rules.mk",
    "src/tests/support/config_module_stub.c",
    "src/tests/test_lsp.c",
    "src/tests/test_mcp_client_registry.c",
)

BUILD_PATHS = ("src/Makefile", "src/tests/Rules.mk")


def build_plan(makefile: str, rules: str) -> list[str]:
    """Compare the actual probe's compiler/linker commands and dependencies.

    Whole Makefiles also own unrelated modules. Expanding the probe target in
    an isolated object directory retains flags, recipes and dependency changes
    without freezing every other build target to the evidence commit.
    """
    include = "include tests/Rules.mk"
    if makefile.count(include) != 1:
        raise ValueError("probe Makefile must include tests/Rules.mk exactly once")
    with tempfile.TemporaryDirectory(prefix="aimee-s1-build-") as directory:
        root = Path(directory)
        (root / "Rules.mk").write_text(rules)
        (root / "Makefile").write_text(makefile.replace(include, f"include {root}/Rules.mk"))
        command = [
            "make", "--dry-run", "--always-make", "--no-print-directory",
            "-f", str(root / "Makefile"), f"OBJDIR={root}/obj",
            "GIT_VERSION=s1-build-contract", "GIT_COMMIT_TIME=1700000000",
            f"{root}/obj/tests/unit-test-lsp",
        ]
        result = subprocess.run(command, cwd=ROOT / "src", text=True,
                                capture_output=True, check=True, timeout=60)
        return [line.replace(directory, "<probe-build>")
                for line in result.stdout.splitlines() if line.strip()]


def knowledge_namespace(text: str) -> str:
    """Normalize only the reviewed domain rename, preserving frozen evidence."""
    text = text.replace("modules/db2/c", "modules/kb/c")
    text = re.sub(r"(?<![A-Za-z0-9])db2(?=[_/.-]|$)", "kb_store", text)
    text = re.sub(r"(?<![A-Za-z0-9])DB2(?=[_]|$)", "KB_STORE", text)
    return text.replace("unit-test-kb_store", "unit-test-kb-store").replace(
        "kb_store-test-template", "kb-store-test-template")


def build_files_match(candidate_commit: str) -> bool:
    candidate = [git_output("show", f"{candidate_commit}:{path}") for path in BUILD_PATHS]
    current = [(ROOT / path).read_text() for path in BUILD_PATHS]
    # The retired memory include directory is absent and supplied no LSP
    # inputs. Remove only that exact obsolete flag from the frozen recipe;
    # every remaining compiler argument, dependency and command must match.
    if any(p.is_file() for p in (ROOT / "src/modules/memory/include").rglob("*")):
        return False
    candidate[0] = candidate[0].replace(" -Imodules/memory/include", "")
    # Oct 29: the dead roadmap dispatch loop and its module directory were
    # removed; roadmap.h, its one header, moved to src/kb. The probe includes
    # nothing from it. Remove only that obsolete flag, and only while the
    # directory is truly gone.
    if (ROOT / "src/modules/roadmap").exists():
        return False
    candidate[0] = candidate[0].replace(" -Imodules/roadmap", "")
    # Retired CSS migration assistant module directory (src/modules/css).
    # The LSP probe includes nothing from it. Remove only that obsolete flag,
    # and only while the directory is truly gone.
    if (ROOT / "src/modules/css").exists():
        return False
    candidate[0] = candidate[0].replace(" -Imodules/css", "")
    # Retired empty/non-existent legacy include directories (src/modules/skill,
    # src/modules/agent_eval). The LSP probe includes nothing from them.
    # Remove only those obsolete flags while both directories are truly absent.
    if (ROOT / "src/modules/skill").exists() or (ROOT / "src/modules/agent_eval").exists():
        return False
    candidate[0] = candidate[0].replace(" -Imodules/skill ", " ").replace(
        " -Imodules/agent_eval ", " ")
    # Flat src/kb_*.h headers moved into src/kb/headers; the LSP probe includes
    # nothing from it. Model that exact include flag while src/kb/headers exists.
    # Role module headers (src/modules/kb/include, src/modules/server/include)
    # added for Go role module stage contracts. The LSP probe includes nothing
    # from either directory. Model those exact flags while both exist.
    if (ROOT / "src/modules/kb/include").exists() and (ROOT / "src/modules/server/include").exists():
        candidate[0] = candidate[0].replace(
            "-Imodules/skills/include ",
            "-Imodules/skills/include -Imodules/kb/include -Imodules/server/include ",
        )
    if (ROOT / "src/kb/headers").exists():
        candidate[0] = candidate[0].replace("-Iheaders ", "-Iheaders -Ikb/headers ")
    # Oct 29: the aimee-gateway delivery binary and src/gateway were retired.
    # The probe includes nothing from it. Remove only that obsolete test
    # include flag, and only while the directory is truly gone.
    if (ROOT / "src/gateway").exists():
        return False
    candidate[1] = candidate[1].replace(" -Igateway", "")
    # KB_STORE retirement relocates the same knowledge headers and removes libpq
    # from native linking. This SQLite-backed probe has no PostgreSQL calls.
    # Normalize only those two reviewed changes; retain every other build input.
    if (ROOT / "src/modules/db2").exists():
        return False
    candidate = [knowledge_namespace(text) for text in candidate]
    # Remove the reviewed Make variable before expansion: pkg-config may add
    # a platform-specific -L directory as well as -lpq. Do not discard other
    # linker directories or libraries from either expanded command.
    candidate[0] = candidate[0].replace(" $(PQ_LIB)", "")
    # Oct 18 cleanup: the platform facade moved byte-for-byte, and the probe's
    # existing util wrappers now link the portable Base64 archive. Model the
    # exact added include paths, archive rule and dependency in the frozen build;
    # compare every other command/flag/input as before (no Makefile exemption).
    # Dead platform_net.{c,h} shim was retired; LSP uses POSIX pipes/IPC only
    # and never references platform_net. Remove it from the frozen recipe only
    # while src/shared/platform_net.c is absent.
    if (ROOT / "src/shared/platform_net.c").exists():
        return False
    candidate[0] = candidate[0].replace(" posix/platform_net.c", "").replace(
        " windows/platform_net.c", "").replace("posix/platform_net.c ", "").replace(
        "windows/platform_net.c ", "")
    candidate[0] = candidate[0].replace(
        " -Icore/connection/include", " -Icore/codec/include -Icore/types/include -Icore/connection/include")
    codec = """OURO_AUDIT_LIB = build/deps/ouroboros-ring/current/lib/libouroboros-audit.a
OURO_CODEC_LIB = build/deps/ouroboros-ring/current/lib/libouroboros-codec.a
OURO_CONNECTION_LIB = build/deps/ouroboros-ring/current/lib/libouroboros-connection.a
OURO_PLATFORM_LIB = build/deps/ouroboros-ring/current/lib/libouroboros-platform.a
$(OURO_AUDIT_LIB) $(OURO_CODEC_LIB) $(OURO_CONNECTION_LIB) $(OURO_PLATFORM_LIB): ;
CORE_CODEC_SRCS = core/codec/ouroboros_codec_compat.c
CORE_CODEC_OBJS = $(CORE_CODEC_SRCS:%.c=$(OBJDIR)/%.o)
CORE_CODEC_ARCHIVE = $(OBJDIR)/libaimee-core-codec.a
CORE_CODEC_LIB = $(CORE_CODEC_ARCHIVE) $(OURO_CODEC_LIB)
$(OBJDIR)/core/codec/ouroboros_codec_compat.o: C_FLAGS += -fno-lto
$(CORE_CODEC_ARCHIVE): $(CORE_CODEC_OBJS)
\t@mkdir -p $(dir $@)
\t$(AR) rcs $@ $^
"""
    candidate[0] = candidate[0].replace("include tests/Rules.mk", codec + "\ninclude tests/Rules.mk")
    # Connection and codec implementations moved into ouroboros-ring (v0.5.1),
    # leaving thin compatibility wrappers in core/{codec,connection}/ and linking
    # the installed ouroboros-{codec,connection} archives. Model the exact source
    # and archive rules in the frozen build; every other command/flag must match.
    old_conn = """CORE_CONNECTION_SRCS = core/connection/auth.c core/connection/control.c \\
                  core/connection/endpoint.c core/connection/http1.c \\
                  core/connection/socket.c
ifneq ($(OS),Windows_NT)
CORE_CONNECTION_SRCS += core/connection/tls_openssl.c
endif
ifeq ($(WITH_TLS),1)
CORE_CONNECTION_SRCS += core/connection/native_tls_identity.c core/connection/native_tls_path.c
ifeq ($(OS),Windows_NT)
CORE_CONNECTION_SRCS += core/connection/native_tls_schannel.c
else ifeq ($(shell uname -s),Darwin)
CORE_CONNECTION_SRCS += core/connection/native_tls_securetransport.c
else
CORE_CONNECTION_SRCS += core/connection/native_tls_openssl.c
endif
endif
CORE_CONNECTION_OBJS = $(CORE_CONNECTION_SRCS:%.c=$(OBJDIR)/%.o)
CORE_CONNECTION_LIB = $(OBJDIR)/libaimee-core-connection.a"""
    new_conn = """CORE_CONNECTION_SRCS = core/connection/ouroboros_connection_compat.c \\
                       core/connection/ouroboros_tls_openssl_compat.c
ifeq ($(WITH_TLS),1)
CORE_CONNECTION_SRCS += core/connection/ouroboros_native_tls_compat.c
endif
CORE_CONNECTION_OBJS = $(CORE_CONNECTION_SRCS:%.c=$(OBJDIR)/%.o)
CORE_CONNECTION_ARCHIVE = $(OBJDIR)/libaimee-core-connection.a
CORE_CONNECTION_LIB = $(CORE_CONNECTION_ARCHIVE) $(OURO_CONNECTION_LIB)"""
    if old_conn not in candidate[0]:
        return False
    candidate[0] = candidate[0].replace(old_conn, new_conn, 1)
    candidate[0] = candidate[0].replace(
        "$(CORE_CONNECTION_LIB): $(CORE_CONNECTION_OBJS)",
        "$(CORE_CONNECTION_ARCHIVE): $(CORE_CONNECTION_OBJS)",
        1,
    )
    candidate[0] = candidate[0].replace(
        "$(HARDEN_L_FLAGS) -lsqlite3",
        "$(HARDEN_L_FLAGS) $(OURO_AUDIT_LIB) -lsqlite3",
    )
    candidate[0] = re.sub(
        r"^(L_MINIMAL)(\s*=.*)$",
        lambda match: match[0] + " $(OURO_CONNECTION_LIB) $(CORE_CODEC_LIB) $(OURO_PLATFORM_LIB)",
        candidate[0],
        flags=re.MULTILINE,
    )
    candidate[0] = re.sub(
        r"^(L_CORE)(\s*=.*)$",
        lambda match: match[0] + " $(CORE_CODEC_LIB) $(OURO_PLATFORM_LIB)",
        candidate[0],
        flags=re.MULTILINE,
    )
    candidate[1] = candidate[1].replace(
        "$(TEST_TARGETS): | $(CORE_CONNECTION_LIB)",
        "$(TEST_TARGETS): $(CORE_CODEC_LIB) | $(CORE_CONNECTION_LIB)")
    # The eight accessor shards are now one table-expanded implementation;
    # all 1,122 preprocessed function bodies were checked against their originals.
    for index in range(8):
        for suffix in (".c", ".o"):
            old = f"config_client_accessors_{index}{suffix}"
            replacement = f"config_client_accessors{suffix}" if index == 0 else ""
            for file in range(2):
                candidate[file] = candidate[file].replace(
                    "$(OBJDIR)/" + old, "$(OBJDIR)/" + replacement if replacement else "")
                candidate[file] = candidate[file].replace(old, replacement)
    # PR #3091 shares the optional committed-code mutation observer with all
    # test targets. LSP does not call it and unused sections are discarded.
    # Model this exact additional object in the frozen recipe, rather than
    # ignoring added objects, compiler flags, or arbitrary link inputs.
    candidate[1] = candidate[1].replace(
        "KB_STORE_TEST_BACKEND_OBJ = $(OBJDIR)/tests/aimee_pg_sqlite_shim.o\n",
        "KB_STORE_TEST_BACKEND_OBJ = $(OBJDIR)/tests/aimee_pg_sqlite_shim.o "
        "$(OBJDIR)/kb_store/index_observer.o\n")
    candidate[1] += "\n$(OBJDIR)/kb_store/index_observer.o: C_FLAGS += -Imodules/kb/include\n"
    frozen_plan = build_plan(*candidate)
    # Oct 27: the ring moved to github.com/RakuenSoftware/ouroboros-ring and is
    # linked as an installed package under build/deps/ouroboros-ring. Its include
    # path replaced core/event_bus/include in C_FLAGS, and thin-client objects
    # (platform, dstr) no longer carry it at all because CLIENT_C_FLAGS is fixed
    # before the ring include is added. The probe's 42 sources include no ring
    # header directly. Drop exactly the ring's include flag, wherever the
    # installation it names lives, and the old core one.
    # Oct 27: GCC builds add -fno-ipa-bit-cp to compile and LTO link (GCC 15.2
    # miscompiles a live int parameter as constant 0). It disables one
    # optimization pass and adds no input; drop exactly that token.
    # Every other flag, input and command must still match.
    def without_ring_include(plan: list[str]) -> list[str]:
        return [" ".join(("-flto" if token == "-flto=auto" else token) for token in line.split()
                         if token not in ("-Icore/event_bus/include", "-fno-ipa-bit-cp")
                         and not RING_INCLUDE_FLAG.fullmatch(token))
                for line in plan]
    return without_ring_include(frozen_plan) == without_ring_include(build_plan(*current))
# The proxy adds a thin-client source and a separate test prerequisite. Neither
# changes the LSP probe's inputs or recipe. Do not exempt entire Makefiles:
# removing an LSP object, changing flags, or weakening a test must still fail.
# Pairs are (reviewed release text, frozen equivalent), not regexes or globs.
REVIEWED_BUILD_INTEGRATIONS = {
    "src/Makefile": (
        ("CLI_SRCS += http_content_encoding.c\nCLI_SRCS += cli_proxy.c\n",
         "CLI_SRCS += http_content_encoding.c\n"),
    ),
    "src/tests/Rules.mk": (
        ('.PHONY: proxy-tests\nproxy-tests: $(BINARY)\n'
         '\tAIMEE_TEST_PROXY_BINARY="$(abspath $(BINARY))" python3 ../scripts/tests/test_thin_client_proxy.py -v\n\n'
         'unit-tests: $(UNIT_TEST_P1_PREREQ) $(BINARY) proxy-tests ',
         'unit-tests: $(UNIT_TEST_P1_PREREQ) $(BINARY) '),
    ),
}


def reviewed_build_equivalent(path: str, frozen: str, current: str) -> bool:
    integrations = REVIEWED_BUILD_INTEGRATIONS.get(path)
    if not integrations:
        return False
    for release_text, frozen_text in integrations:
        if current.count(release_text) == 1:
            current = current.replace(release_text, frozen_text, 1)
    return current.strip() == frozen.strip()


# Exact memory-only integrations in shared MCP files. Reverse these literal
# blocks before comparing the entire file to the frozen S1 source. No function,
# schema, golden assertion, or path is exempted from the remaining comparison.
REVIEWED_MEMORY_INTEGRATIONS = json.loads(
    Path(__file__).with_name("s1-memory-integration.json").read_text()
)


def reviewed_memory_equivalent(path: str, frozen: str, current: str) -> bool:
    integrations = REVIEWED_MEMORY_INTEGRATIONS.get(path)
    if not integrations:
        return False
    current = knowledge_namespace(current)
    frozen = knowledge_namespace(frozen)
    for block in integrations:
        release_text = knowledge_namespace(block["release_text"])
        frozen_text = knowledge_namespace(block["frozen_text"])
        if current.count(release_text) != 1:
            return False
        current = current.replace(release_text, frozen_text, 1)
    return current.strip() == frozen.strip()


# Exact IR host integrations after the reviewed testing release: Git family
# resolution before tool admission and its catalog-test regressions/scratch
# initialization, tools-owner metadata assertions and primary orchestration
# wrappers over the same MCP catalog.
# No LSP implementation, schema, golden signature, or probe input
# is excluded. Reverse these blocks, then retain the complete frozen comparison.
REVIEWED_HOST_INTEGRATIONS = json.loads(
    Path(__file__).with_name("s1-host-integration.json").read_text()
)

# Preserve the earlier reviewed host integration and its immutable candidate
# pins. Reverse only the exact shared-file source-custody/formatting blocks,
# then run the existing complete frozen-source comparison below.
REVIEWED_SOURCE_CUSTODY_INTEGRATIONS = json.loads(
    Path(__file__).with_name("s1-source-custody-integration.json").read_text()
)["paths"]


# The graph tools reuse the reviewed memory renderer and receipt attachment.
# Reverse these exact independent additions before the older custody layer.
REVIEWED_TYPED_GRAPH_INTEGRATIONS = json.loads(
    Path(__file__).with_name("s1-typed-graph-integration.json").read_text()
)["paths"]

# Cross-repo git actions command adds schema parameters and golden-registry keys
# without changing any LSP surface or provider probe input.
REVIEWED_GIT_ACTIONS_INTEGRATIONS = json.loads(
    Path(__file__).with_name("s1-git-actions-integration.json").read_text()
)["paths"]


def source_custody_integration_base(path: str, current: str) -> str:
    actions_blocks = REVIEWED_GIT_ACTIONS_INTEGRATIONS.get(path, [])
    if actions_blocks and all(current.count(block["release_text"]) == 1 for block in actions_blocks):
        for block in actions_blocks:
            current = current.replace(block["release_text"], block["frozen_text"], 1)
    graph_blocks = REVIEWED_TYPED_GRAPH_INTEGRATIONS.get(path, [])
    if graph_blocks and all(current.count(block["release_text"]) == 1 for block in graph_blocks):
        for block in graph_blocks:
            current = current.replace(block["release_text"], block["frozen_text"], 1)
    blocks = REVIEWED_SOURCE_CUSTODY_INTEGRATIONS.get(path, [])
    if blocks and all(current.count(block["release_text"]) == 1 for block in blocks):
        for block in blocks:
            current = current.replace(block["release_text"], block["frozen_text"], 1)
    return current


def host_integration_base(path: str, current: str) -> str | None:
    current = source_custody_integration_base(path, current)
    blocks = REVIEWED_HOST_INTEGRATIONS.get(path)
    if not blocks:
        return None
    for block in blocks:
        if current.count(block["release_text"]) != 1:
            return None
        current = current.replace(block["release_text"], block["frozen_text"], 1)
    return current


def reviewed_host_equivalent(path: str, frozen: str, current: str) -> bool:
    base = host_integration_base(path, current)
    return base is not None and (
        base.strip() == frozen.strip() or reviewed_memory_equivalent(path, frozen, base)
    )


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser()
    parser.add_argument("--probe-report", type=Path, required=True)
    parser.add_argument("--candidate-commit", required=True)
    parser.add_argument("--candidate-src-tree", required=True)
    parser.add_argument("--cold-starts", type=int, required=True)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--assert-release-candidate", action="store_true")
    return parser.parse_args()


def git_output(*args: str) -> str:
    return subprocess.run(
        ["git", *args], cwd=ROOT, text=True, capture_output=True, check=True
    ).stdout.strip()


def provider_errors(report: dict[str, Any], cold_starts: int) -> list[str]:
    errors: list[str] = []
    providers = report.get("providers")
    if not isinstance(providers, list):
        return ["probe report does not contain a provider list"]
    names = [provider.get("name") for provider in providers]
    if names != ["gopls", "pyright"]:
        errors.append("probe report must contain gopls and pyright in order")
    minimum_successes = math.ceil(cold_starts * 0.95)
    for provider in providers:
        name = provider.get("name", "unknown")
        if not provider.get("available"):
            errors.append(f"{name}: pinned binary is missing")
        if provider.get("cold_start_attempts") != cold_starts:
            errors.append(f"{name}: cold-start denominator is incomplete")
        if provider.get("cold_start_successes", 0) < minimum_successes:
            errors.append(f"{name}: fewer than 95 percent of clean cold starts passed")
        trials = provider.get("trials")
        if not isinstance(trials, list) or len(trials) != cold_starts:
            errors.append(f"{name}: retained trial denominator is incomplete")
        if provider.get("reference_recall") != 1.0:
            errors.append(f"{name}: checked reference recall is incomplete")
        if provider.get("reference_false_positive_rate") != 0.0:
            errors.append(f"{name}: checked reference result has false positives")
    return errors


def validate(
    report: dict[str, Any], candidate_commit: str, candidate_src_tree: str,
    cold_starts: int,
) -> dict[str, Any]:
    errors: list[str] = []
    head = git_output("rev-parse", "HEAD")
    release_src_tree = git_output("rev-parse", "HEAD:src")
    ancestor = subprocess.run(
        ["git", "merge-base", "--is-ancestor", candidate_commit, "HEAD"], cwd=ROOT
    ).returncode == 0
    candidate_paths = git_output(
        "diff", "--name-only", CANDIDATE_BASE, candidate_commit, "--", "src"
    ).splitlines()
    changed = git_output(
        "diff", "--name-only", candidate_commit, "--", *PROTECTED_PATHS
    ).splitlines()
    reviewed_build_paths = []
    for path in changed:
        if path in REVIEWED_BUILD_INTEGRATIONS and reviewed_build_equivalent(
            path, git_output("show", f"{candidate_commit}:{path}"),
            (ROOT / path).read_text(),
        ):
            reviewed_build_paths.append(path)
    changed = [path for path in changed if path not in reviewed_build_paths]
    if any(path in BUILD_PATHS for path in changed):
        try:
            if build_files_match(candidate_commit):
                reviewed_build_paths.extend(path for path in changed if path in BUILD_PATHS)
                changed = [path for path in changed if path not in BUILD_PATHS]
        except (OSError, ValueError, subprocess.SubprocessError) as exc:
            errors.append(f"could not verify semantic-context build contract: {exc}")
    reviewed_host_paths = [
        path for path in changed if reviewed_host_equivalent(
            path, git_output("show", f"{candidate_commit}:{path}"),
            (ROOT / path).read_text(),
        )
    ]
    changed = [path for path in changed if path not in reviewed_host_paths]
    reviewed_memory_paths = [
        path for path in changed if reviewed_memory_equivalent(
            path, git_output("show", f"{candidate_commit}:{path}"),
            (ROOT / path).read_text(),
        )
    ]
    changed = [path for path in changed if path not in reviewed_memory_paths]
    untracked = git_output(
        "ls-files", "--others", "--exclude-standard", "--", *PROTECTED_PATHS
    ).splitlines()

    if not ancestor:
        errors.append("frozen candidate commit is not an ancestor of the release checkout")
    if candidate_paths != list(PROTECTED_PATHS):
        errors.append("protected path manifest does not equal the candidate source diff")
    if changed:
        errors.append("protected semantic-context files differ from the frozen candidate")
    if untracked:
        errors.append("untracked files overlap the protected semantic-context surface")
    if report.get("schema_version") != 1:
        errors.append("probe report schema version is not 1")
    if report.get("candidate_commit") != candidate_commit:
        errors.append("probe report candidate commit does not match the release pin")
    if report.get("candidate_src_tree") != candidate_src_tree:
        errors.append("probe report source tree does not match the frozen evidence pin")
    if report.get("checkout_src_tree") != release_src_tree:
        errors.append("probe report was not produced from the current release source tree")
    if report.get("cold_starts_per_provider") != cold_starts:
        errors.append("probe report cold-start denominator does not match the release gate")
    errors.extend(provider_errors(report, cold_starts))

    return {
        "schema_version": 1,
        "purpose": "S1 descendant release-checkout validation",
        "candidate_commit": candidate_commit,
        "candidate_src_tree": candidate_src_tree,
        "candidate_base_commit": CANDIDATE_BASE,
        "candidate_changed_src_paths": candidate_paths,
        "release_commit": head,
        "release_src_tree": release_src_tree,
        "probe_source_commit": report.get("source_commit"),
        "probe_checkout_src_tree": report.get("checkout_src_tree"),
        "candidate_is_ancestor": ancestor,
        "protected_paths": list(PROTECTED_PATHS),
        "changed_protected_paths": changed,
        "reviewed_build_integration_paths": reviewed_build_paths,
        "reviewed_memory_integration_paths": reviewed_memory_paths,
        "reviewed_host_integration_paths": reviewed_host_paths,
        "untracked_protected_paths": untracked,
        "cold_starts_per_provider": cold_starts,
        "release_candidate_matched": not errors,
        "release_candidate_errors": errors,
    }


def main() -> int:
    args = parse_args()
    if not re.fullmatch(r"[0-9a-f]{40}", args.candidate_commit):
        raise SystemExit("--candidate-commit must be a full lowercase commit SHA")
    if not re.fullmatch(r"[0-9a-f]{40}", args.candidate_src_tree):
        raise SystemExit("--candidate-src-tree must be a full lowercase Git tree ID")
    if args.cold_starts < 1:
        raise SystemExit("--cold-starts must be positive")
    report = json.loads(args.probe_report.read_text())
    result = validate(
        report, args.candidate_commit, args.candidate_src_tree, args.cold_starts
    )
    rendered = json.dumps(result, indent=2, sort_keys=True) + "\n"
    if args.output:
        args.output.write_text(rendered)
    else:
        sys.stdout.write(rendered)
    if args.assert_release_candidate and result["release_candidate_errors"]:
        # The report may be written to a file CI never prints; say why here.
        for error in result["release_candidate_errors"]:
            print(f"validate_s1_release_candidate: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
