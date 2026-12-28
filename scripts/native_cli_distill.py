#!/usr/bin/env python3
"""Distill verified `aimee.trajectory.v2` exports into native CLI training JSONL.

Supports two outputs for local LLM specialization on Radiance + vLLM:
  1. LoRA SFT traces (`--mode lora`, rank 8-16): full multi-turn trajectories
     rendered in the target model family's native tool envelope (`qwen4` /
     `qwen3_8` `<tool_call><function=aimee_cli>...`, `gemma4`
     `<|tool_call>call:aimee_cli{...}<tool_call|>`, `inkling2_mini`
     `<|message_model|>aimee_cli<|content_invoke_tool_json|>...<|end_message|>`,
     `deepseek` `<｜DSML｜function_calls><｜DSML｜invoke name="aimee_cli">...`,
     `minimax` `]<]minimax[>[<tool_call>...]`, or `glm5`
     `<tool_call>aimee_cli<arg_key>...<arg_value>...</tool_call>`),
     with completed-hop reasoning blocks pruned and only verified-success
     episodes retained.
  2. Slot-1 soft-prompt calibration pairs (`--mode soft-prompt`): first-hop
     `(prompt -> aimee_cli call)` pairs targeting the 5-family / 14-verb CLI
     floor without touching model weights.

Usage:
  python3 scripts/native_cli_distill.py --input trajectories.jsonl \\
      --output train_qwen4.jsonl --model qwen4 --mode lora
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path
from typing import Any

# Canonical mapping from legacy/MCP tool names to the 5-family CLI floor.
TOOL_TO_CLI: dict[str, tuple[str, list[str]]] = {
    "find_symbol": ("index find", ["symbol", "identifier", "name", "query"]),
    "index_find": ("index find", ["symbol", "identifier", "name", "query"]),
    "code_search": ("index hybrid", ["query", "phrase"]),
    "index_hybrid": ("index hybrid", ["query", "phrase"]),
    "index_find_callers": ("index callers", ["symbol", "name"]),
    "index_structure": ("index structure", ["path", "file"]),
    "index_span": ("index span", ["path", "file", "start", "end"]),
    "preview_blast_radius": ("index blast-radius", ["path", "file"]),
    "search_memory": ("memory search", ["query"]),
    "memory_search": ("memory search", ["query"]),
    "memory_get": ("memory get", ["id"]),
    "memory_store": ("memory store", ["key", "value"]),
    "memory_supersede": ("memory supersede", ["id"]),
    "git": ("git", ["command", "ref", "message"]),
    "git_status": ("git status", []),
    "git_diff": ("git diff", ["ref"]),
    "git_log": ("git log", ["count"]),
    "git_commit": ("git commit", ["message"]),
    "git_push": ("git push", []),
    "delegate": ("delegate", ["role", "prompt"]),
    "delegate_status": ("delegate status", ["job_id"]),
    "get_help": ("help", ["topic", "group"]),
}

ALLOWED_PREFIXES = (
    "index find",
    "index hybrid",
    "index callers",
    "index structure",
    "index span",
    "index blast-radius",
    "memory search",
    "memory get",
    "memory store",
    "memory supersede",
    "git",
    "delegate",
    "help",
)

THINK_RE = re.compile(r"<think>.*?</think>\s*", re.DOTALL)
MINIMAX_THOUGHT_RE = re.compile(r"<mm:think>.*?</mm:think>\s*", re.DOTALL)
GEMMA_THOUGHT_RE = re.compile(r"<\|channel>thought.*?<channel\|>\s*", re.DOTALL)
INKLING_THOUGHT_RE = re.compile(
    r"(?:<\|message_model\|>)?<\|content_thinking\|>.*?<\|end_message\|>\s*", re.DOTALL
)


def map_tool_call_to_cli(name: str, arguments: dict[str, Any] | str) -> tuple[str, list[str]] | None:
    if isinstance(arguments, str):
        try:
            arguments = json.loads(arguments)
        except json.JSONDecodeError:
            arguments = {}
    if not isinstance(arguments, dict):
        arguments = {}

    if name == "aimee_cli":
        cmd = str(arguments.get("command", "")).strip()
        if cmd.startswith("aimee "):
            cmd = cmd[6:].strip()
        if not any(cmd == p or cmd.startswith(p + " ") for p in ALLOWED_PREFIXES):
            return None
        raw_args = arguments.get("args", [])
        args = [str(a) for a in raw_args] if isinstance(raw_args, list) else []
        return (cmd, args)

    if name == "index":
        sub = str(arguments.get("command", "")).strip()
        cmd = f"index {sub}" if sub else "index hybrid"
        if cmd not in ALLOWED_PREFIXES:
            return None
        args = [str(v) for k, v in arguments.items() if k != "command" and v not in (None, "")]
        return (cmd, args)

    mapped = TOOL_TO_CLI.get(name)
    if not mapped:
        return None
    cmd, arg_keys = mapped
    args: list[str] = []
    for key in arg_keys:
        val = arguments.get(key)
        if val is not None and str(val) != "":
            args.append(str(val))
    return (cmd, args)


def render_native_call(model: str, cmd: str, args: list[str]) -> str:
    if model == "gemma4":
        args_lit = json.dumps(args, ensure_ascii=False)
        return f'<|tool_call>call:aimee_cli{{command:"{cmd}",args:{args_lit}}}<tool_call|>'
    if model == "inkling2_mini":
        payload = json.dumps(
            {"name": "aimee_cli", "args": {"command": cmd, "args": args}},
            ensure_ascii=False,
            separators=(",", ":"),
        )
        return f"<|message_model|>aimee_cli<|content_invoke_tool_json|>{payload}<|end_message|>"
    if model == "deepseek":
        args_lit = json.dumps(args, ensure_ascii=False)
        return (
            "<｜DSML｜function_calls>\n"
            '<｜DSML｜invoke name="aimee_cli">\n'
            f'<｜DSML｜parameter name="command" string="true">{cmd}</｜DSML｜parameter>\n'
            f'<｜DSML｜parameter name="args" string="false">{args_lit}</｜DSML｜parameter>\n'
            "</｜DSML｜invoke>\n"
            "</｜DSML｜function_calls>"
        )
    if model == "minimax":
        items = "".join(f"]<]minimax[>[<item>{a}]<]minimax[>[</item>" for a in args)
        return (
            "]<]minimax[>[<tool_call>\n"
            ']<]minimax[>[<invoke name="aimee_cli">'
            f"]<]minimax[>[<command>{cmd}]<]minimax[>[</command>"
            f"]<]minimax[>[<args>{items}]<]minimax[>[</args>"
            "]<]minimax[>[</invoke>\n"
            "]<]minimax[>[</tool_call>"
        )
    if model == "glm5":
        args_lit = json.dumps(args, ensure_ascii=False)
        return (
            "<tool_call>aimee_cli"
            f"<arg_key>command</arg_key><arg_value>{cmd}</arg_value>"
            f"<arg_key>args</arg_key><arg_value>{args_lit}</arg_value>"
            "</tool_call>"
        )
    # qwen4 / qwen3_8 native XML format
    args_lit = json.dumps(args, ensure_ascii=False)
    return (
        "<tool_call>\n"
        "<function=aimee_cli>\n"
        f"<parameter=command>{cmd}</parameter>\n"
        f"<parameter=args>{args_lit}</parameter>\n"
        "</function>\n"
        "</tool_call>"
    )


def strip_completed_think(text: str) -> str:
    text = THINK_RE.sub("", text)
    text = MINIMAX_THOUGHT_RE.sub("", text)
    text = GEMMA_THOUGHT_RE.sub("", text)
    text = INKLING_THOUGHT_RE.sub("", text)
    return text.strip()


def distill_record(
    rec: dict[str, Any], model: str, mode: str, require_verified: bool
) -> list[dict[str, Any]]:
    if rec.get("schema") not in (None, "aimee.trajectory.v2"):
        return []
    if require_verified and rec.get("outcome") != "verified_success":
        return []
    messages = rec.get("messages")
    if not isinstance(messages, list) or not messages:
        return []

    rendered_msgs: list[dict[str, str]] = []
    first_hop_pairs: list[dict[str, Any]] = []
    last_user = ""
    has_cli_call = False

    for idx, msg in enumerate(messages):
        if not isinstance(msg, dict):
            continue
        role = str(msg.get("role", ""))
        content = str(msg.get("content", "") or "")
        tool_calls = msg.get("tool_calls") or []
        is_last = idx == len(messages) - 1

        if role == "user":
            last_user = content
            rendered_msgs.append({"role": "user", "content": content})
        elif role == "assistant":
            clean_text = content if is_last else strip_completed_think(content)
            parts = [clean_text] if clean_text else []
            for tc in tool_calls:
                fn = tc.get("function", tc) if isinstance(tc, dict) else {}
                mapped = map_tool_call_to_cli(str(fn.get("name", "")), fn.get("arguments", {}))
                if not mapped:
                    continue
                cmd, args = mapped
                call_str = render_native_call(model, cmd, args)
                parts.append(call_str)
                has_cli_call = True
                if last_user and not first_hop_pairs:
                    first_hop_pairs.append(
                        {
                            "model": model,
                            "prompt": last_user,
                            "target": call_str,
                            "cli_cmd": cmd,
                            "cli_args": args,
                        }
                    )
            if parts:
                rendered_msgs.append({"role": "assistant", "content": "\n".join(parts)})
        elif role == "tool":
            # Wrap bounded tool observation in native envelope.
            body = content[:4096]
            if model == "gemma4":
                wrapped = f"<|tool_response>{body}<tool_response|>"
            elif model == "inkling2_mini":
                wrapped = f"<|message_tool|>aimee_cli<|content_text|>{body}<|end_message|>"
            elif model == "deepseek":
                wrapped = f"<function_results>\n{body}\n</function_results>"
            elif model == "minimax":
                wrapped = f"<response>\n{body}\n</response>"
            else:
                wrapped = f"<tool_response>\n{body}\n</tool_response>"
            rendered_msgs.append({"role": "user", "content": wrapped})

    if not has_cli_call:
        return []

    if mode == "soft-prompt":
        return first_hop_pairs

    return [
        {
            "schema": "aimee.native_cli_sft.v1",
            "model": model,
            "session_id": rec.get("session_id", ""),
            "messages": rendered_msgs,
        }
    ]


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--input", required=True, type=Path, help="Input aimee.trajectory.v2 JSONL")
    ap.add_argument("--output", required=True, type=Path, help="Output training JSONL")
    ap.add_argument(
        "--model",
        choices=("qwen4", "qwen3_8", "gemma4", "inkling2_mini", "deepseek", "minimax", "glm5"),
        default="qwen4",
    )
    ap.add_argument("--mode", choices=("lora", "soft-prompt"), default="lora")
    ap.add_argument("--allow-unverified", action="store_true", help="Include non-verified rows")
    args = ap.parse_args(argv)

    written = 0
    with args.input.open("r", encoding="utf-8") as fin, args.output.open(
        "w", encoding="utf-8"
    ) as fout:
        for line in fin:
            line = line.strip()
            if not line:
                continue
            rec = json.loads(line)
            for item in distill_record(
                rec, args.model, args.mode, require_verified=not args.allow_unverified
            ):
                fout.write(json.dumps(item, ensure_ascii=False) + "\n")
                written += 1
    print(f"native_cli_distill: wrote {written} {args.mode} examples for {args.model}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
