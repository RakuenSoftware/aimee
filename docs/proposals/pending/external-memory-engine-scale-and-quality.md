# External memory retrieval scale and answer quality

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Completed integration:** [external-memory-conversation-support.md](../done/external-memory-conversation-support.md).
- **Archived foundations:** [replaceable memory](../done/unified-aimee-nodes-and-replaceable-memory.md) and [independent durable backends](../done/independent-durable-memory-backends.md).
- **Contract:** [reusable external memory contract](../../architecture/external-memory-contract.md). Native PostgreSQL memory is exempt from the external adapter contract.

## Completed baseline (PR #3005, PR #3020, PR #3024, v1.0.2)

Cognee (`server-go/modules/memory/cognee/`) and Hillock (`server-go/modules/memory/hillock/`) run as selectable backends behind the Go `memory` owner (`server-go/modules/memory/backend.go`), using independent durable compatibility catalogs (`server-go/modules/memory/backendstore/`), governed outbound HTTP via `egress`, and Vault-managed credentials. First-start backend selection is wired in the setup wizard, and Hillock candidate qualification runs in CI.

Recall, personal/shared composition, briefing, verified export, fresh admission after erasure (`Forget` / `ResetDerived`), source revalidation, send barriers, and portable record migration are implemented. Synthetic 100/1,000/10,000-record workloads pass a 30-second deadline for both external providers, and eight conversational retrieval fixtures plus real E2B answer fixtures pass for native, Hillock, and Cognee (see [qualification evidence](../../validation/memory-backend-completion-2026-10-11/README.md)).

## Remaining work

1. **Representative scale and concurrency qualification:** Measure multi-needle semantic recall, query latency, concurrent workload behavior, and restart/indexing time across realistic corpora. The independent catalog currently scans eligible records (up to its 64 MiB bound) and selects a bounded lexical candidate pool (4 for Cognee, 256 for Hillock) for provider ranking; this avoids corpus-size refusals but is explicitly non-exhaustive.
2. **Real-model cold indexing under shipping deadlines:** A real E2B/Bekko Cognee run passed only with an extended diagnostic deadline after failing the shipping bridge timeout. Qualify or redesign Cognee cold indexing so real-model indexing meets shipping request budgets without silently truncating or falling back to native.
3. **Multi-speaker semantic answer-quality comparison:** Compare real-model Cognee and Hillock retrieval and answer quality against native on attributed, multi-speaker trajectories covering entity disambiguation, exact units, corrections, negation, paraphrases, and topic return. Deterministic model fixtures prove integration, not real-model quality.
4. **Optional persistent indexes and background jobs:** If scale measurements require it, add optional asynchronous/persistent indexing behind `memory` + `egress` with mandatory scope, exact revision, and `ResetDerived` erasure controls.
5. **Explicit optional extended profiles:** Add opt-in graph, extraction, learning, or procedure profiles only for justified Aimee features. Native PostgreSQL's extended SQL APIs remain non-mandatory for external backends. Hillock's confirmed upstream graph/extractor defects remain documented in the [capability assessment](../../../integrations/hillock/CAPABILITY_GAP_ASSESSMENT.md); the supported stateless HDC ranker bypasses those components.
6. **Live conversational qualification:** Complete end-to-end Discord and multi-speaker qualification under [conversational memory](conversational-memory-and-human-interaction.md).

## Acceptance criteria

- Real-model Cognee and Hillock runs pass representative multi-needle semantic recall, concurrent load, and cold-indexing latency budgets within shipping deadlines, returning `ErrCapacity` or `ErrUnavailable` rather than silently truncating or falling back to native.
- Paired answer-quality reports compare native, Cognee, and Hillock on frozen multi-speaker trajectories with declared candidate bounds, latency, and token cost.
- Any optional persistent index or extended profile passes placement isolation (`store=user` vs `store=kb`), revision-exact revalidation, and `Forget`/`ResetDerived` erasure verification in CI before enablement.
- No production default-backend switch is made without explicit operator opt-in and passing qualification gates.
