package kb

import (
	"encoding/json"
	"testing"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func TestAnalyzeStylesheetAndSpecificity(t *testing.T) {
	css := `
/* header */
#nav .btn.primary:hover {
  color: red !important;
  padding: 4px 8px;
}
@media (max-width: 768px) {
  .card, .panel { display: block; }
}
`
	sheet := AnalyzeStylesheet(css)
	if len(sheet.Rules) != 3 {
		t.Fatalf("rules = %d, want 3", len(sheet.Rules))
	}
	r0 := sheet.Rules[0]
	if r0.SpecA != 1 || r0.SpecB != 3 || r0.SpecC != 0 {
		t.Fatalf("specificity = (%d,%d,%d), want (1,3,0)", r0.SpecA, r0.SpecB, r0.SpecC)
	}
	if len(r0.Declarations) != 2 || !r0.Declarations[0].Important || r0.Declarations[0].Value != "red" {
		t.Fatalf("declarations = %+v", r0.Declarations)
	}
	if sheet.Rules[1].AtContext != "@media (max-width: 768px)" {
		t.Fatalf("at_context = %q", sheet.Rules[1].AtContext)
	}
}

func TestExtractClassTokensAndRenderOracle(t *testing.T) {
	tokens := ExtractClassTokens(`<div className="btn primary"><span class="primary badge"></span></div>`, 16)
	if len(tokens) != 3 || tokens[0] != "btn" || tokens[1] != "primary" || tokens[2] != "badge" {
		t.Fatalf("tokens = %v", tokens)
	}

	reqBytes, _ := json.Marshal(CSSRenderCompareRequest{
		Version:    1,
		BeforeJSON: `{"nodes":[{"ref":"button.cta","styles":{"color":"rgb(0,0,0)","display":"flex"}}]}`,
		AfterJSON:  `{"nodes":[{"ref":"button.cta","styles":{"color":"rgb(255,0,0)","display":"flex"}}]}`,
	})
	reply, status := handleCSSRenderCompare(ring.ModuleInvocation{StageID: StageCSSRenderCompare}, reqBytes)
	if status != ring.ModuleStatusOK {
		t.Fatalf("status = %d, want OK", status)
	}
	var res CSSRenderCompareResult
	if err := json.Unmarshal(reply, &res); err != nil {
		t.Fatal(err)
	}
	if res.Equal || len(res.Diffs) != 1 || res.Diffs[0].Property != "color" || res.Diffs[0].Kind != "changed" {
		t.Fatalf("compare result = %+v", res)
	}
}
