// Curator pipeline stage descriptions shared by the webchat Settings page and
// the standalone aimee-kb console Pipeline page. Kept in a dedicated leaf
// module so the single-file console bundle does not pull the full 30 KB
// Settings help catalog.
export const CURATOR_STAGE_HELP: Record<string, string> = {
  kb_curator_extract_docs_enabled:
    "Curator: extract structured claims and entities from ingested documents (LLM). The entry stage for document knowledge; feeds claim indexing and contradiction detection.",
  kb_curator_extract_code_enabled:
    "Curator: extract code units (functions/types) from indexed source for the code knowledge graph (LLM).",
  kb_curator_resolve_entities_enabled:
    "Curator: resolve and deduplicate extracted entities into canonical records (LLM).",
  kb_curator_index_narrative_enabled:
    "Curator: embed narrative summaries into the vector store (CPU/index lane).",
  kb_curator_index_claims_enabled:
    "Curator: embed extracted claims into curator_claim_vectors — the prerequisite for contradiction detection (CPU/index lane).",
  kb_curator_detect_contradictions_enabled:
    "Curator: flag contradicting claims (same subject + attribute, different value) as 'contradicts' artifact links (CPU/index lane). Requires claim indexing to be on.",
  kb_curator_index_code_unit_enabled:
    "Curator: embed extracted code units into the vector store (CPU/index lane).",
  kb_curator_link_artifacts_enabled:
    "Curator: build relationship links between related artifacts (CPU/index lane).",
  kb_curator_synthesize_enabled:
    "Curator: synthesize per-topic summaries from clustered knowledge (LLM).",
  kb_curator_promote_entity_enabled:
    "Curator: promote well-supported entities to durable canonical status (LLM).",
  kb_curator_projection_graph_enabled:
    "Curator: publish the code projection graph (typed edges per changed project) and refresh cross-repo metadata (CPU/index lane).",
  kb_curator_cross_repo_graph_enabled:
    "Curator: keep cross-repo precision metadata (identities, routes, build deps, distinctiveness) fresh; also gates cross-repo dependency resolution. Refreshed alongside the projection graph.",
  kb_evidence_embed_enabled:
    "Curator: embed evidence spans backing each claim, for grounding and citation (CPU/index lane).",
};
