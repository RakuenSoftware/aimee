# IR sole path: implementation and qualification residual

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Archived parent:** [`ir-sole-path-and-pluggable-stages.md`](../done/ir-sole-path-and-pluggable-stages.md)

## Implemented continuation (verified against current codebase)

Supported provider ingress, response parsing, and streaming run through canonical IR (`src/modules/ir/`) and deterministic wire adapters (`src/modules/translation/`) with registered request and response stages:

- Canonical streaming is enabled by default; no default-off relay switch remains. Paths requiring policy or completion repair buffer before canonical delivery.
- The retired legacy bypasses (`raw_responses`, `anthropic_stream_feed_openai`, `anthropic_stream_finish`, `build_provider_body`, `translate_request`, `aimee_ir_build_provider_body`, and `aimee_ir_shadow_compare_bodies`) are removed from `src/server/`. Native-format handling remains confined to explicit translation boundaries.
- Mutation-aware replay preserves untouched native request/cache data and rebuilds edited requests.
- The IR bypass checker (`scripts/check_ir_bypass.py`, covered by `scripts/tests/test_check_ir_bypass.py`) blocks reintroduction of retired paths and guards migrated consumers; its exception ledger is empty.
- Canonical primary/delegate history, model switching, browser controls, source-bound native replay, and honest legacy-import fidelity are implemented. Canonical output-limit retry classification is repaired; browser failure-terminal delivery is being qualified.
- Pinned SDK/provider fixtures and actual store/kernel journeys establish the recorded supported-path behavior; they do not establish live upstream vendor acceptance.

## Ownership and Module Doctrine alignment

- **`src/modules/ir/` & `src/modules/translation/`** own canonical message/response/stream representation and deterministic wire conversion.
- **Go modules (`response-composition`, `routing`, `execution-policy`, `economizer`, `providers`)** own policy, stage selection, provider resolution, and response-composition decisions over the event bus; C transport adapters (`src/server/`) perform mechanical HTTP/SSE transport with no parallel wire-to-wire translation.

## Remaining qualification and promotion

1. **Final-source qualification:** Qualify the final integrated commit with the local regression gates, fresh CI, and every configured deployment tier. Earlier green commits do not qualify subsequent changes.
2. **Live consumer repairs & failure-terminal delivery:** Complete live browser qualification (including failure-terminal delivery and any consumer repairs exposed by live testing).
3. **Upstream/subscription acceptance boundary:** Retain the explicit distinction between pinned fixture coverage and live upstream/subscription acceptance, which remains separately unqualified.
4. **Independent approval & production promotion:** Obtain the recorded independent approving identity and live-control evidence required by [`OWNERS.md`](../../../OWNERS.md) before production promotion; then verify actual KB-free capture and reuse on `.100` through the supported deployment path.
5. **Platform and profile boundaries:** macOS/Windows thin-client builds do not establish native server execution on those platforms. Unsupported native/credential profiles remain explicitly refused.

The [current handoff](../../IR_MIGRATION_HANDOFF.md) records qualification state, deferred work, platform limits, and promotion obligations. This proposal does not claim a completed production rollout.
