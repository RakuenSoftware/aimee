# Documentation

Start here:

| If you want to… | Read |
| --- | --- |
| install aimee | [Quickstart](QUICKSTART.md) |
| deploy or upgrade services | [Deployment](DEPLOYMENT.md) (including [embedded Linux](DEPLOYMENT.md#embedded-linux-runtime)) and [upgrading](UPGRADING.md) |
| use the CLI and browser | [Manual](../MANUAL.md) |
| understand Server versus KB | [Server and KB](SERVER_AND_KB.md) |
| understand the system | [Architecture](ARCHITECTURE.md) |
| understand the new runtime spine | [Event bus](EVENT_BUS.md) |
| configure a deployment | [Settings](SETTINGS.md) and [generated configuration](gen/configuration.md) |
| call the API | [Public API](PUBLIC_API.md) and [generated routes](gen/api-v1.md) |
| find a command | [Generated command reference](gen/cli-commands.md) |
| operate delegates and workflows | [Delegates](DELEGATES.md), [sandbox](DELEGATE_SANDBOX.md), [role permissions](DELEGATE_ROLE_PERMISSIONS.md), and [workflows](WORKFLOWS.md) |
| understand memory and retrieval | [Memory boundary](MEMORY.md), [knowledge](KNOWLEDGE.md), [curator](CURATOR_PIPELINE.md), and [retrieval](retrieval-stack.md) |
| understand how memory is shipped and provisioned | [Memory boundary](MEMORY.md), [Deployment](DEPLOYMENT.md#memory) and [memory module](modules/memory.md) |
| upgrade an existing deployment | [Upgrading](UPGRADING.md) |
| deliver memory to a supported local model | [Native memory plugin](NATIVE_MEMORY_PLUGIN.md) |
| prepare a Discord chatbot with Gemma4 E2B | [Discord bridge](../modules/discord/README.md) |
| understand KB scaling and model placement | [KB fleet and model placement](KB_FLEET.md) |
| check support or feature state | [Compatibility](COMPATIBILITY.md) and [status](STATUS.md) |
| diagnose a failure | [Troubleshooting](TROUBLESHOOTING.md) |
| compare released and integration behavior | [What's new](WHATS_NEW.md) and [upgrading](UPGRADING.md) |
| cut a release | [Releasing](RELEASING.md) |
| write or review documentation | [Documentation voice and maintenance](WRITING.md) |
| set budgets, rate limits, or a model catalog | [Teams, budgets, and rate limits](ORG_GOVERNANCE.md) |
| work on aimee itself | [Technical reference](../src/README.md) and [owners](../OWNERS.md) |
| see where the project is going | [Roadmap](ROADMAP.md) and [proposals](PROPOSALS.md) |

## Current baseline

The latest published application release is
[1.3.0](https://github.com/RakuenSoftware/aimee/releases/tag/v1.3.0)
([release notes](releases/v1.3.0/RELEASE_NOTES.md)). Existing 1.2.x deployments upgrade in place
([Upgrading](UPGRADING.md#upgrade-from-12x)). Earlier 1.1.x deployments require a clean install
([1.2.0 notes](releases/v1.2.0/RELEASE_NOTES.md)), and 1.0.2 deployments moving across the
memory-boundary split follow [Upgrade from 1.0.2](UPGRADING.md#upgrade-from-102). The 1.0.1
release prepared [five signed native-memory model bundles](releases/v1.0.1/README.md) and their
installation documentation. The intended 0.3.0 release shipped on 2026-08-04.
Integration work and open PRs can be newer than the release images; each guide identifies that
boundary where it matters. Start with [What's new](WHATS_NEW.md) and [Feature status](STATUS.md).

Architecture figures live in `docs/images/architecture/`. Regenerate their SVGs with
`python3 docs/images/architecture/render.py` after changing the authoring source.

## Product guides

- [Commands](COMMANDS.md)
- [Code intelligence](CODE_INTELLIGENCE.md)
- [Roundtables](ENSEMBLE.md)
- [Workflows](WORKFLOWS.md) and [workflow actions](WORKFLOW_ACTIONS.md)
- [Autonomous development](AUTONOMOUS_DEVELOPMENT.md)
- [Workspaces](WORKSPACES.md)
- [Personas](personas.md)
- [Anchored editing](anchored-editing.md)
- [Structured PDF ingestion](STRUCTURED_PDF.md)
- [Choosing a synthesis model](SYNTHESIS_MODELS.md): which model to run, measured
- [KB inference](KB_LLM_BACKENDS.md), [local inference](LOCAL_INFERENCE.md) and [synthesis tiers](AIMEE_KB_SYNTH_TIERS.md)
- [Embedder selection](embedder-sweep.md)
- [Browser workspace](DASHBOARD.md), [VS Code](VSCODE.md), and [KB console](KB_CONSOLE.md)
- [Context economizer](features/economizer.md), [tool-output condensation](features/tool-output-condensation.md),
  and [canonical response parsing](features/ir-only-response-parsing.md)
- [Reverse engineering module](modules/reverse-engineering.md): optional read-only static inspection (`aimee re`)
- [Agent reference](agent.md), returned by the `get_help` MCP tool

## Security and operations

- [Security model](SECURITY.md)
- [Storage ownership](STORAGE_TIERS.md)
- [Thin clients](THIN_CLIENT.md)
- [Web git security](WEBCHAT_GIT_SECURITY.md)
- [Sandbox verification](DELEGATE_SANDBOX_VERIFY.md)
- [Benchmarks](BENCHMARKS.md)
- [Change the KB embedder](runbooks/change-embedder.md)
- [Vault key rotation](runbooks/vault-master-key-rotation.md)
- [Org-vault credential rotation](runbooks/org-vault-credential-rotation.md)
- [Witness evidence and egress gate](runbooks/witness-evidence-and-egress-gate.md)
- [Workflow autonomy](wfe-autonomy-runbook.md)
- [Observability security](runbooks/observability-security.md)
- [Appliance state recovery](runbooks/appliance-state-recovery.md)
- [Retrieval readiness and recovery](runbooks/retrieval-readiness-and-recovery.md)
- [Virtual-context alerts](observability/virtual-context-alerts.md)
- [WORM audit worker](WORM_WORKER.md)

## Engineering

- [Agent Memory Atlas review and improvement priorities](reviews/agent-memory-atlas-2026-09-29.md)
- [Module contracts](modules/README.md)
- [Technical reference](../src/README.md)
- [Observability module](modules/observability.md)
- [Core C libraries](core/connection.md): [event bus](core/event-bus.md) and
  [repository extraction](core/repository-extraction.md)
- [Turn integrity](architecture/turn-integrity.md)
- [Ring decisions](https://github.com/RakuenSoftware/ouroboros-ring/blob/main/spec/decisions.md)
  and [arena payloads](https://github.com/RakuenSoftware/ouroboros-ring/blob/main/docs/arena-payloads.md),
  in the ring's repository
- [Fold pipeline order](dev/fold-pipeline-order.md)
- [Go rewrite direction](dev/GO_REWRITE.md)
- [Workflow ownership](dev/WFE_OWNERSHIP.md)
- [Sanitizer call-site register](SANITIZER_CALL_SITES.md)
- [Route parity](v1-op-parity-buildout.md)
- [Lean refactor audit](lean-refactor-audit.md)
- [Refactor baselines](refactor-baselines.md)

## Source of truth

Generated files under `docs/gen/` come from the command registry, configuration descriptors, and
route descriptors. Change the source, then run:

```bash
make -C src docs-gen
make -C src docs-gen-check
```

`docs/proposals/` records design work. A file under `done/` explains why a feature was built; it is
not the user manual. A file under `pending/` may describe work that has not shipped. Benchmark and
validation reports preserve the conditions and results of a particular run. Current behavior lives
in the guides above and, finally, in the code and generated references.
