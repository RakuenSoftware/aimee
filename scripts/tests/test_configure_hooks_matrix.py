#!/usr/bin/env python3
"""Golden compatibility matrix for configure-hooks.sh.

Each declared adapter must preserve unrelated configuration, install exactly one
managed entry, and produce byte-identical files on a second run.
"""

import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]


class ConfigureHooksMatrixTest(unittest.TestCase):
    def test_supported_adapter_matrix_is_merge_safe_and_idempotent(self):
        self.assert_adapter_matrix()

    def test_large_existing_configs_are_merge_safe_and_idempotent(self):
        # Exceed pipe capacity so an early-exiting output check cannot race the
        # writer and accidentally store the combined MCP/hooks output as JSON.
        self.assert_adapter_matrix(padding="x" * (48 * 1024))

    def assert_adapter_matrix(self, padding=""):
        with tempfile.TemporaryDirectory(prefix="aimee-hook-matrix-") as tmp:
            home = Path(tmp)
            adapters = {
                "claude": (home / ".claude/settings.json", None),
                "gemini": (home / ".gemini/settings.json", None),
                "codex": (home / ".codex/hooks.json", home / ".codex/mcp-config.json"),
                "copilot": (home / ".copilot/config.json", home / ".copilot/mcp-config.json"),
            }
            for name, (hooks_path, mcp_path) in adapters.items():
                hooks_path.parent.mkdir(parents=True, exist_ok=True)
                hooks_path.write_text(
                    json.dumps(
                        {
                            "padding": padding,
                            "unrelated": {"adapter": name, "keep": True},
                            "hooks": {
                                "UnrelatedEvent": [
                                    {
                                        "matcher": "*",
                                        "hooks": [{"type": "command", "command": "keep-me"}],
                                    }
                                ]
                            },
                        }
                    )
                )
                if mcp_path:
                    mcp_path.write_text(
                        json.dumps({
                            "unrelated": name,
                            "padding": padding,
                            "mcpServers": {"keep": {"command": "x"}},
                        })
                    )

            vscode = home / ".config/Code/User/mcp.json"
            vscode.parent.mkdir(parents=True)
            vscode.write_text(json.dumps({"unrelated": "vscode", "servers": {"keep": {"command": "x"}}}))

            ag_dir = home / ".gemini/config"
            ag_dir.mkdir(parents=True, exist_ok=True)
            ag_hooks = ag_dir / "hooks.json"
            ag_mcp = ag_dir / "mcp_config.json"
            ag_rule = ag_dir / "rules/aimee.md"
            ag_hooks.write_text(
                json.dumps({
                    "keep-hook": {
                        "PreToolUse": [{"matcher": "run_command", "hooks": [{"command": "keep-me"}]}]
                    }
                })
            )
            ag_mcp.write_text(
                json.dumps({
                    "unrelated": "antigravity",
                    "padding": padding,
                    "mcpServers": {"keep": {"command": "x"}},
                })
            )

            mm_dir = home / ".minimax"
            mm_dir.mkdir(parents=True, exist_ok=True)
            mm_hooks = mm_dir / "hooks.json"
            mm_mcp = mm_dir / "mcp.json"
            mm_hooks.write_text(
                json.dumps({
                    "unrelated": "minimax-code",
                    "padding": padding,
                    "hooks": {
                        "PreToolUse": [
                            {"matcher": "bash", "hooks": [{"type": "command", "command": "keep-me", "timeout": 5}]}
                        ]
                    },
                })
            )
            mm_mcp.write_text(
                json.dumps({
                    "unrelated": "minimax-code",
                    "padding": padding,
                    "mcpServers": {"keep": {"command": "x"}},
                })
            )

            env = os.environ.copy()
            env.update({"HOME": str(home), "OSTYPE": "linux-gnu", "TERM": "dumb"})
            command = ["bash", str(ROOT / "configure-hooks.sh")]
            result = subprocess.run(command, env=env, cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

            managed_paths = (
                [v for pair in adapters.values() for v in pair if v]
                + [vscode, ag_hooks, ag_mcp, ag_rule, mm_hooks, mm_mcp]
            )
            first = {path: path.read_bytes() for path in managed_paths}
            result = subprocess.run(command, env=env, cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            second = {path: path.read_bytes() for path in managed_paths}
            self.assertEqual(first, second, "a second installation must be byte-for-byte idempotent")

            for name, (hooks_path, mcp_path) in adapters.items():
                hooks = json.loads(hooks_path.read_text())
                self.assertEqual(hooks["padding"], padding)
                self.assertEqual(hooks["unrelated"], {"adapter": name, "keep": True})
                self.assertIn("UnrelatedEvent", hooks["hooks"])
                managed_commands = [
                    hook["command"]
                    for entries in hooks["hooks"].values()
                    for entry in entries
                    for hook in entry.get("hooks", [])
                    if "aimee" in hook.get("command", "")
                ]
                self.assertGreaterEqual(len(managed_commands), 2)
                self.assertEqual(len(managed_commands), len(set(managed_commands)))
                mcp = json.loads((mcp_path or hooks_path).read_text())
                self.assertIn("aimee", mcp["mcpServers"])
                if mcp_path:
                    self.assertEqual(mcp["padding"], padding)
                    self.assertEqual(mcp["unrelated"], name)
                    self.assertIn("keep", mcp["mcpServers"])

            vscode_config = json.loads(vscode.read_text())
            self.assertEqual(vscode_config["unrelated"], "vscode")
            self.assertIn("keep", vscode_config["servers"])
            self.assertIn("aimee", vscode_config["servers"])

            ag_hooks_cfg = json.loads(ag_hooks.read_text())
            self.assertIn("keep-hook", ag_hooks_cfg)
            self.assertIn("aimee", ag_hooks_cfg)
            self.assertIn("SessionStart", ag_hooks_cfg["aimee"])
            self.assertIn("PreToolUse", ag_hooks_cfg["aimee"])
            self.assertIn("PostToolUse", ag_hooks_cfg["aimee"])
            ag_mcp_cfg = json.loads(ag_mcp.read_text())
            self.assertEqual(ag_mcp_cfg["padding"], padding)
            self.assertEqual(ag_mcp_cfg["unrelated"], "antigravity")
            self.assertIn("keep", ag_mcp_cfg["mcpServers"])
            self.assertIn("aimee", ag_mcp_cfg["mcpServers"])
            self.assertTrue(ag_rule.exists())
            rule_text = ag_rule.read_text()
            self.assertIn("trigger: always_on", rule_text)
            self.assertIn("`git_status`", rule_text)
            self.assertNotIn("command not found", result.stderr)

            mm_hooks_cfg = json.loads(mm_hooks.read_text())
            self.assertTrue(mm_hooks_cfg["enabled"])
            self.assertEqual(mm_hooks_cfg["padding"], padding)
            self.assertEqual(mm_hooks_cfg["unrelated"], "minimax-code")
            self.assertEqual(mm_hooks.stat().st_mode & 0o777, 0o600)
            mm_cmds = [
                h["command"]
                for entries in mm_hooks_cfg["hooks"].values()
                for g in entries
                for h in g.get("hooks", [])
                if "aimee" in h.get("command", "")
            ]
            self.assertEqual(len(mm_cmds), 4)
            self.assertTrue(
                all(
                    1 <= h.get("timeout", 5) <= 10
                    for entries in mm_hooks_cfg["hooks"].values()
                    for g in entries
                    for h in g.get("hooks", [])
                )
            )
            self.assertTrue(
                any(
                    h.get("command") == "keep-me"
                    for g in mm_hooks_cfg["hooks"]["PreToolUse"]
                    for h in g.get("hooks", [])
                )
            )
            mm_mcp_cfg = json.loads(mm_mcp.read_text())
            self.assertEqual(mm_mcp_cfg["padding"], padding)
            self.assertEqual(mm_mcp_cfg["unrelated"], "minimax-code")
            self.assertIn("keep", mm_mcp_cfg["mcpServers"])
            self.assertIn("aimee", mm_mcp_cfg["mcpServers"])


if __name__ == "__main__":
    unittest.main()
