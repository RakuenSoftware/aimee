# Native attention delivery of runtime personas and goals

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Completed runtime foundation:** [runtime-personas-conversational-goals.md](../done/runtime-personas-conversational-goals.md) (PR #3018).

This proposal covers only the remaining model-plugin work for delivering runtime personas and goals via native attention banks rather than textual prompt injection.

## Current boundary

Aimee's Go server/memory runtime owns operator-authorized persona and goal state, scope authorization, lifecycle transitions, and the versioned `aimee.behavior.v1` handoff manifest. Native model-plugin source and release live in the Qwen/model-plugin repository (`aimee-qwen`), communicating with Aimee over the declared provider/egress boundary. Existing native record ingestion does not yet expose a qualified request-scoped persona/goal bank selector.

Native memory is not required to conform to the external backend contract (`docs/architecture/external-memory-contract.md`); this manifest defines the application-to-model-plugin handoff, not a requirement on Cognee or Hillock.

## Required deliverables (model-plugin integration)

1. **Authenticated `aimee.behavior.v1` intake:** Accept operator-authorized, scoped `aimee.behavior.v1` source manifests distinct from retrieved factual memories. Recheck current authority on warm reuse; treat the manifest's `authority` field as metadata, never a credential, and require an authenticated operator source binding.
2. **Unconditional active selection:** Always select the active persona and active goal independent of relevance search and retrieval record caps. Paused, review, and terminal goals must never be injected.
3. **Model-bound instruction-bearing banks:** Prepare model-specific conditioning banks bound to exact checkpoint digest, adapter/version, precision, and position protocol. Treat their content as persona/goal conditioning rather than factual recall, and measure instruction-following adherence.
4. **Atomic snapshot acknowledgement:** Acknowledge the exact scope, manifest hash, and slot versions used by each inference request. Select one snapshot atomically; never mix old/new persona banks or allow cross-channel/cache collisions. Retire replaced banks and exclude inactive goals. Separate reusable persona/goal-definition banks from frequently changing progress state so routine turns do not force cold preparation.
5. **Explicit capability negotiation:** Negotiate native attention capability explicitly. Fall back to documented textual context only when attention delivery is optional; when requested as required, refuse rather than silently injecting persona/goal prose into the prompt. Keep core authority in the stable system layer.
6. **Real budget accounting:** Count native conditioning against the actual attention/state budget (including prompt positions and recurrent state) and report preparation/reuse costs.

## Optional follow-ups

- Prewarm several profiles to reduce cold-switch latency.
- Share a common objective across scopes while keeping persona and evidence separately scoped.
- Auditable quote-backed semantic progress proposals (retaining operator-defined literal milestones and forbidding the model from self-declaring final goal success).
- Model-specific adherence/interference scores across persona, fact, and goal banks.

## Acceptance criteria

- End-to-end validation passes for cold/warm switching, return-to-default, goal pause/replacement/completion, concurrent isolated scopes, revocation, restart, and stale in-flight turns.
- When native attention delivery is acknowledged, zero persona/goal prose appears in the textual prompt, and the response receipt matches the exact active manifest hash and slot versions.
- When native attention is unavailable and marked required, inference fails closed with an explicit capability refusal; neither attention banks nor context instructions can grant tools, schedule turns, or prove goal completion.
