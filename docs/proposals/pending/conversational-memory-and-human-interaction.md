# Conversational memory and human interaction

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Scope:** Durable, useful conversational memory for Aimee and the Discord bridge across all selectable memory backends (native PostgreSQL, Cognee, and Hillock). Bot-to-bot conversations remain unlimited for chaos and behavior testing.

## Completed baseline (PR #3020, PR #3024, v1.0.2)

The optional `conversation-v2` Discord profile and reusable external conversation contract ([`docs/architecture/external-memory-contract.md`](../../architecture/external-memory-contract.md)) are implemented and qualified on native, Cognee, and Hillock (see [qualification evidence](../../validation/memory-backend-completion-2026-10-11/README.md)):

- Admitted episodes are captured before inference and rebuilt from the selected memory owner (`server-go/modules/memory/`, with `backendstore/`, `cognee/`, and `hillock/`) after restart.
- Raw text, authenticated speaker identity, and original measurement units are preserved; bot turns remain agent-authored evidence rather than world facts.
- Prompt assembly uses the deployed chat template and tokenizer for exact final-prompt budgeting, with whole-turn/record omission receipts and model-usage equality checks.
- Durable purpose, partner, decision, question, constraint, feedback, and preference pointers are rebuilt from canonical human episodes; source deletion invalidates revocation and resolution controls, and preferences carry finite scoped lifetimes.
- Source revalidation (`source_revalidation.go`) and send barriers (`source_release.go`) protect delivery; capture/recall outages permit ordinary conversation with an explicit memory-unavailable notice.
- Eight targeted trajectory checks and seven real E2B answer checks per backend cover topic return, pronouns, corrections, roleplay, expiry, privacy, deletion, and outage.

## Remaining deliverables

1. **Full served-view and claim-card assembly:** Wire the existing Go MR-12 served views (`served_view.go`, `served_view_store.go`), MR-13 disposable task projections, and MR-04 lineage/claim cards directly into general conversational context assembly across both `store=user` (Server) and `store=kb` (KB), replacing any remaining narrow custom packers while keeping backend-neutral contracts.
2. **General multi-speaker semantic and claim-type coverage:** Distinguish speaker claims, verified facts, self-reports, third-party reports, quotes, jokes, fiction, and test assertions across arbitrary measurement domains and multi-speaker threads. Preserve non-independence (a bot restating a human claim is never independent corroboration) and update current/historical claims on corrections before inference.
3. **Complete before/after benefit evaluation:** Run a powered, frozen multi-speaker trajectory suite comparing before/after exact answer correctness, source attribution, unsupported-claim rate, useful context, latency, and token cost across native, Cognee, and Hillock (with each backend's declared candidate bounds).
4. **Provenance-bound human feedback loop:** Connect confirmed conversational failures into reproducible regression trajectories and scoped human feedback that improves answer behavior without treating bot agreement, repetition, or engagement as truth or reward.

## Acceptance criteria

- Frozen multi-speaker trajectories cover: exact unit preservation across domains (e.g., 69 cm vs feet); mistaken human/entity links; "who told you?" attribution; conflicting reporters; jokes/roleplay followed by real correction; pronoun follow-ups; explicit preferences and expiry; topic return after restart; deleted/private memories; backend outage; and an unbounded multi-bot exchange.
- All trajectories run identically against native, Cognee, and Hillock profiles over the Go `memory` bus contract (with `egress` + Vault for external backends and zero direct SQL or HTTP from feature modules).
- Before/after reports measure answer correctness, attribution accuracy, unsupported claims, latency, and exact token cost; retrieval counts alone are never accepted as proof of conversational benefit, and no learned policy is auto-promoted from these fixtures.

Related producer work remains in [auto-population](memory-auto-population-phase4.md), while fitted ranking and activation are owned by [ranking/feedback](retrieval-ranking-feedback-and-promotion.md) and [MR promotion residuals](memory-reliability-promotion-and-adapter-residuals.md).
