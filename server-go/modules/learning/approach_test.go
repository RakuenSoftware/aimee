package learning

import (
	"encoding/json"
	"testing"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func TestApproachTokens(t *testing.T) {
	t.Parallel()
	if got := ApproachTokens("Rebuild the search index", 512); got != "rebuild search index" {
		t.Fatalf("got %q, want %q", got, "rebuild search index")
	}
	if got := ApproachTokens("REBUILD, the -- search_index!", 512); got != "rebuild search index" {
		t.Fatalf("got %q, want %q", got, "rebuild search index")
	}
	if got := ApproachTokens("index index index rebuild", 512); got != "index rebuild" {
		t.Fatalf("got %q, want %q", got, "index rebuild")
	}
	if got := ApproachTokens("", 512); got != "" {
		t.Fatalf("empty input: got %q", got)
	}
	if got := ApproachTokens("a to of an", 512); got != "" {
		t.Fatalf("short words: got %q", got)
	}
	if got := ApproachTokens("rebuild search index", 10); got != "rebuild" {
		t.Fatalf("bounded buffer: got %q, want %q", got, "rebuild")
	}
}

func TestApproachSignature(t *testing.T) {
	t.Parallel()
	a := ApproachSignature("Rebuild the search index")
	b := ApproachSignature("rebuild   SEARCH-index...")
	if len(a) != 32 {
		t.Fatalf("signature len=%d, want 32", len(a))
	}
	if a != "05bdbfd57cee1e9e84fae72de9bd5b70" {
		t.Fatalf("signature=%q, want exact C parity 05bdbfd57cee1e9e84fae72de9bd5b70", a)
	}
	if a != b {
		t.Fatalf("normalized mismatch: %q != %q", a, b)
	}
	c := ApproachSignature("Rebuild the vector store")
	if a == c {
		t.Fatalf("distinct goals collided: %q", a)
	}
}

func TestApproachOverlap(t *testing.T) {
	t.Parallel()
	a := ApproachTokens("rebuild the search index", 512)
	b := ApproachTokens("rebuild the search index", 512)
	if got := ApproachOverlap(a, b); got != 1.0 {
		t.Fatalf("identical overlap=%v, want 1.0", got)
	}
	c := ApproachTokens("please rebuild the search index now", 512)
	if got := ApproachOverlap(a, c); got < 0.5 {
		t.Fatalf("similar overlap=%v, want >= 0.5", got)
	}
	d := ApproachTokens("delete the customer database", 512)
	if got := ApproachOverlap(a, d); got != 0.0 {
		t.Fatalf("disjoint overlap=%v, want 0.0", got)
	}
	if got := ApproachOverlap("", ""); got != 0.0 {
		t.Fatalf("empty overlap=%v, want 0.0", got)
	}
}

func TestHandleApproachStage(t *testing.T) {
	t.Parallel()
	inv := ring.ModuleInvocation{StageID: StageApproach}

	reqBytes, _ := json.Marshal(ApproachRequest{Version: 1, Op: "tokens", Text: "Rebuild the search index", OutLen: 512})
	respBytes, status := Handle(inv, reqBytes)
	if status != ring.ModuleStatusOK {
		t.Fatalf("tokens status=%v, want OK", status)
	}
	var resp ApproachResponse
	if err := json.Unmarshal(respBytes, &resp); err != nil {
		t.Fatalf("unmarshal tokens response: %v", err)
	}
	if resp.Tokens != "rebuild search index" {
		t.Fatalf("tokens=%q, want %q", resp.Tokens, "rebuild search index")
	}

	sigReq, _ := json.Marshal(ApproachRequest{Version: 1, Op: "signature", Text: "Rebuild the search index"})
	sigRespBytes, status := Handle(inv, sigReq)
	if status != ring.ModuleStatusOK {
		t.Fatalf("signature status=%v, want OK", status)
	}
	var sigResp ApproachResponse
	if err := json.Unmarshal(sigRespBytes, &sigResp); err != nil {
		t.Fatalf("unmarshal signature response: %v", err)
	}
	if sigResp.Signature != ApproachSignature("Rebuild the search index") {
		t.Fatalf("signature mismatch: %q", sigResp.Signature)
	}

	ovReq, _ := json.Marshal(ApproachRequest{Version: 1, Op: "overlap", TokensA: "rebuild search index", TokensB: "rebuild search"})
	ovRespBytes, status := Handle(inv, ovReq)
	if status != ring.ModuleStatusOK {
		t.Fatalf("overlap status=%v, want OK", status)
	}
	var ovResp ApproachResponse
	if err := json.Unmarshal(ovRespBytes, &ovResp); err != nil {
		t.Fatalf("unmarshal overlap response: %v", err)
	}
	if ovResp.Overlap < 0.66 || ovResp.Overlap > 0.67 {
		t.Fatalf("overlap=%v, want ~0.6667", ovResp.Overlap)
	}

	if _, status := Handle(ring.ModuleInvocation{StageID: StageApproach, DeadlineNS: 1}, reqBytes); status != ring.ModuleStatusCancelled {
		t.Fatalf("cancelled status=%v, want Cancelled", status)
	}
	if _, status := Handle(inv, []byte(`{"version":2,"op":"tokens"}`)); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("bad version status=%v, want InvalidRequest", status)
	}
	if _, status := Handle(inv, []byte(`{"version":1,"op":"unknown"}`)); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("bad op status=%v, want InvalidRequest", status)
	}
}
