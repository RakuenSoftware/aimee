package kb

import (
	"encoding/json"
	"fmt"
	"sort"
	"strings"
	"unicode"
)

// CSSDeclaration mirrors css_declaration_t from the legacy C CSS analyzer (retired).
type CSSDeclaration struct {
	Property  string `json:"property"`
	Value     string `json:"value"`
	Important bool   `json:"important"`
	Line      int    `json:"line"`
}

// CSSRule mirrors css_rule_t from the legacy C CSS analyzer (retired).
type CSSRule struct {
	Selector     string           `json:"selector"`
	AtContext    string           `json:"at_context,omitempty"`
	SpecA        int              `json:"spec_a"`
	SpecB        int              `json:"spec_b"`
	SpecC        int              `json:"spec_c"`
	SpecUncert   bool             `json:"spec_uncertain,omitempty"`
	SourceOrder  int              `json:"source_order"`
	StartLine    int              `json:"start_line"`
	EndLine      int              `json:"end_line"`
	Declarations []CSSDeclaration `json:"declarations"`
}

// CSSStylesheet is the parsed CSS stylesheet representation.
type CSSStylesheet struct {
	Rules []CSSRule `json:"rules"`
}

// CSSOracleDiff represents a declaration difference between two computed sets.
type CSSOracleDiff struct {
	Kind        string `json:"kind"` // "added" | "removed" | "changed"
	Property    string `json:"property"`
	BeforeValue string `json:"before_value,omitempty"`
	AfterValue  string `json:"after_value,omitempty"`
}

// CSSRenderNode is a node in a computed-style render snapshot.
type CSSRenderNode struct {
	Ref    string            `json:"ref"`
	Tag    string            `json:"tag,omitempty"`
	Styles map[string]string `json:"styles"`
}

// CSSRenderSnapshot is a parsed computed-style snapshot.
type CSSRenderSnapshot struct {
	Nodes []CSSRenderNode `json:"nodes"`
}

// CSSRenderDiff captures a single node/property diff between render snapshots.
type CSSRenderDiff struct {
	Kind        string `json:"kind"` // "added" | "removed" | "changed" | "node_added" | "node_removed"
	NodeRef     string `json:"node_ref"`
	Property    string `json:"property,omitempty"`
	BeforeValue string `json:"before_value,omitempty"`
	AfterValue  string `json:"after_value,omitempty"`
}

// CSSRenderCompareResult is the structured verdict from comparing two snapshots.
type CSSRenderCompareResult struct {
	Equal bool            `json:"equal"`
	Diffs []CSSRenderDiff `json:"diffs"`
}

func stripCSSComments(src string) string {
	var b strings.Builder
	b.Grow(len(src))
	for i := 0; i < len(src); {
		if i+1 < len(src) && src[i] == '/' && src[i+1] == '*' {
			i += 2
			for i+1 < len(src) && !(src[i] == '*' && src[i+1] == '/') {
				if src[i] == '\n' {
					b.WriteByte('\n')
				}
				i++
			}
			if i+1 < len(src) {
				i += 2
			}
			continue
		}
		b.WriteByte(src[i])
		i++
	}
	return b.String()
}

// SelectorSpecificity computes CSS Selectors Level 3/4 specificity (a, b, c)
// and marks uncertain selectors (such as :is/:not/:where with complex arguments).
func SelectorSpecificity(selector string) (a, b, c int, uncertain bool) {
	s := strings.TrimSpace(selector)
	if s == "" {
		return 0, 0, 0, false
	}
	i := 0
	n := len(s)
	isIdent := func(ch byte) bool {
		return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
			(ch >= '0' && ch <= '9') || ch == '-' || ch == '_'
	}
	for i < n {
		ch := s[i]
		switch {
		case ch == '#':
			a++
			i++
			for i < n && isIdent(s[i]) {
				i++
			}
		case ch == '.':
			b++
			i++
			for i < n && isIdent(s[i]) {
				i++
			}
		case ch == '[':
			b++
			i++
			for i < n && s[i] != ']' {
				i++
			}
			if i < n {
				i++
			}
		case ch == ':':
			if i+1 < n && s[i+1] == ':' {
				c++
				i += 2
				for i < n && isIdent(s[i]) {
					i++
				}
			} else {
				i++
				start := i
				for i < n && isIdent(s[i]) {
					i++
				}
				pseudo := strings.ToLower(s[start:i])
				if pseudo == "where" || pseudo == "is" || pseudo == "has" || pseudo == "not" {
					uncertain = true
				}
				if pseudo == "before" || pseudo == "after" || pseudo == "first-line" || pseudo == "first-letter" {
					c++
				} else if pseudo != "where" {
					b++
				}
				if i < n && s[i] == '(' {
					depth := 1
					i++
					for i < n && depth > 0 {
						if s[i] == '(' {
							depth++
						} else if s[i] == ')' {
							depth--
						}
						i++
					}
				}
			}
		case ch == '*' || ch == '>' || ch == '+' || ch == '~' || unicode.IsSpace(rune(ch)):
			i++
		default:
			if isIdent(ch) {
				c++
				for i < n && isIdent(s[i]) {
					i++
				}
			} else {
				i++
			}
		}
	}
	return a, b, c, uncertain
}

func parseDeclarations(body string, startLine int) []CSSDeclaration {
	var out []CSSDeclaration
	line := startLine
	parts := strings.Split(body, ";")
	for _, raw := range parts {
		trimmed := strings.TrimSpace(raw)
		if trimmed != "" {
			if colon := strings.IndexByte(trimmed, ':'); colon > 0 {
				prop := strings.ToLower(strings.TrimSpace(trimmed[:colon]))
				val := strings.TrimSpace(trimmed[colon+1:])
				important := false
				if idx := strings.LastIndex(strings.ToLower(val), "!important"); idx >= 0 &&
					strings.TrimSpace(val[idx+len("!important"):]) == "" {
					important = true
					val = strings.TrimSpace(val[:idx])
				}
				if prop != "" {
					out = append(out, CSSDeclaration{
						Property:  prop,
						Value:     val,
						Important: important,
						Line:      line,
					})
				}
			}
		}
		line += strings.Count(raw, "\n")
	}
	return out
}

// AnalyzeStylesheet parses CSS rules, nested @-rule contexts, specificity, and
// declarations into a structured CSSStylesheet.
func AnalyzeStylesheet(text string) CSSStylesheet {
	clean := stripCSSComments(text)
	var sheet CSSStylesheet
	var parseBlock func(src string, baseLine int, atCtx string)
	order := 0

	parseBlock = func(src string, baseLine int, atCtx string) {
		i := 0
		n := len(src)
		line := baseLine
		for i < n {
			for i < n && unicode.IsSpace(rune(src[i])) {
				if src[i] == '\n' {
					line++
				}
				i++
			}
			if i >= n {
				break
			}
			startLine := line
			headerStart := i
			for i < n && src[i] != '{' && src[i] != ';' {
				if src[i] == '\n' {
					line++
				}
				i++
			}
			if i >= n {
				break
			}
			header := strings.TrimSpace(src[headerStart:i])
			if src[i] == ';' {
				i++
				continue
			}
			// Match balanced '{' ... '}'
			i++
			bodyStart := i
			bodyStartLine := line
			depth := 1
			for i < n && depth > 0 {
				if src[i] == '\n' {
					line++
				} else if src[i] == '{' {
					depth++
				} else if src[i] == '}' {
					depth--
					if depth == 0 {
						break
					}
				}
				i++
			}
			body := src[bodyStart:i]
			endLine := line
			if i < n && src[i] == '}' {
				i++
			}
			if header == "" {
				continue
			}
			if strings.HasPrefix(header, "@") {
				lower := strings.ToLower(header)
				if strings.HasPrefix(lower, "@media") || strings.HasPrefix(lower, "@supports") ||
					strings.HasPrefix(lower, "@layer") || strings.HasPrefix(lower, "@container") {
					nestedCtx := header
					if atCtx != "" {
						nestedCtx = atCtx + " / " + header
					}
					parseBlock(body, bodyStartLine, nestedCtx)
				}
				continue
			}
			decls := parseDeclarations(body, bodyStartLine)
			for _, sel := range strings.Split(header, ",") {
				sel = strings.TrimSpace(sel)
				if sel == "" {
					continue
				}
				a, b, c, unc := SelectorSpecificity(sel)
				order++
				sheet.Rules = append(sheet.Rules, CSSRule{
					Selector:     sel,
					AtContext:    atCtx,
					SpecA:        a,
					SpecB:        b,
					SpecC:        c,
					SpecUncert:   unc,
					SourceOrder:  order,
					StartLine:    startLine,
					EndLine:      endLine,
					Declarations: decls,
				})
			}
		}
	}

	parseBlock(clean, 1, "")
	return sheet
}

// ExtractClassTokens extracts distinct CSS class tokens from HTML/JSX/TSX/template text.
func ExtractClassTokens(text string, max int) []string {
	if max <= 0 {
		max = 512
	}
	seen := map[string]struct{}{}
	var out []string
	addToken := func(tok string) {
		tok = strings.TrimSpace(tok)
		if tok == "" || len(tok) >= 128 || len(out) >= max {
			return
		}
		if _, dup := seen[tok]; dup {
			return
		}
		seen[tok] = struct{}{}
		out = append(out, tok)
	}

	lower := strings.ToLower(text)
	for _, attr := range []string{"classname=", "class="} {
		idx := 0
		for {
			pos := strings.Index(lower[idx:], attr)
			if pos < 0 {
				break
			}
			pos += idx + len(attr)
			for pos < len(text) && unicode.IsSpace(rune(text[pos])) {
				pos++
			}
			if pos < len(text) && (text[pos] == '"' || text[pos] == '\'') {
				quote := text[pos]
				pos++
				end := strings.IndexByte(text[pos:], quote)
				if end < 0 {
					break
				}
				for _, tok := range strings.Fields(text[pos : pos+end]) {
					addToken(tok)
				}
				idx = pos + end + 1
			} else {
				idx = pos
			}
		}
	}
	return out
}

// CompareDeclarations compares two sets of CSS declarations and returns diffs.
func CompareDeclarations(before, after []CSSDeclaration) []CSSOracleDiff {
	bMap := make(map[string]string, len(before))
	for _, d := range before {
		bMap[d.Property] = d.Value
	}
	aMap := make(map[string]string, len(after))
	for _, d := range after {
		aMap[d.Property] = d.Value
	}
	keys := make([]string, 0, len(bMap)+len(aMap))
	seen := map[string]bool{}
	for k := range bMap {
		if !seen[k] {
			seen[k] = true
			keys = append(keys, k)
		}
	}
	for k := range aMap {
		if !seen[k] {
			seen[k] = true
			keys = append(keys, k)
		}
	}
	sort.Strings(keys)
	var diffs []CSSOracleDiff
	for _, k := range keys {
		bv, inB := bMap[k]
		av, inA := aMap[k]
		switch {
		case !inB && inA:
			diffs = append(diffs, CSSOracleDiff{Kind: "added", Property: k, AfterValue: av})
		case inB && !inA:
			diffs = append(diffs, CSSOracleDiff{Kind: "removed", Property: k, BeforeValue: bv})
		case bv != av:
			diffs = append(diffs, CSSOracleDiff{Kind: "changed", Property: k, BeforeValue: bv, AfterValue: av})
		}
	}
	return diffs
}

// ParseRenderSnapshot decodes either {"nodes":[...]} or [{"ref":...,"styles":{...}}].
func ParseRenderSnapshot(rawJSON string) (CSSRenderSnapshot, error) {
	trimmed := strings.TrimSpace(rawJSON)
	if trimmed == "" {
		return CSSRenderSnapshot{}, fmt.Errorf("empty render snapshot")
	}
	var snap CSSRenderSnapshot
	if strings.HasPrefix(trimmed, "[") {
		if err := json.Unmarshal([]byte(trimmed), &snap.Nodes); err != nil {
			return CSSRenderSnapshot{}, err
		}
		return snap, nil
	}
	if err := json.Unmarshal([]byte(trimmed), &snap); err != nil {
		return CSSRenderSnapshot{}, err
	}
	return snap, nil
}

// CompareRenderSnapshots computes deterministic node and computed-style diffs.
func CompareRenderSnapshots(before, after CSSRenderSnapshot) CSSRenderCompareResult {
	bNodes := make(map[string]CSSRenderNode, len(before.Nodes))
	for _, n := range before.Nodes {
		bNodes[n.Ref] = n
	}
	aNodes := make(map[string]CSSRenderNode, len(after.Nodes))
	for _, n := range after.Nodes {
		aNodes[n.Ref] = n
	}
	refs := make([]string, 0, len(bNodes)+len(aNodes))
	seen := map[string]bool{}
	for r := range bNodes {
		seen[r] = true
		refs = append(refs, r)
	}
	for r := range aNodes {
		if !seen[r] {
			refs = append(refs, r)
		}
	}
	sort.Strings(refs)

	var diffs []CSSRenderDiff
	for _, ref := range refs {
		bn, inB := bNodes[ref]
		an, inA := aNodes[ref]
		if !inB {
			diffs = append(diffs, CSSRenderDiff{Kind: "node_added", NodeRef: ref})
			continue
		}
		if !inA {
			diffs = append(diffs, CSSRenderDiff{Kind: "node_removed", NodeRef: ref})
			continue
		}
		props := make([]string, 0, len(bn.Styles)+len(an.Styles))
		pSeen := map[string]bool{}
		for p := range bn.Styles {
			pSeen[p] = true
			props = append(props, p)
		}
		for p := range an.Styles {
			if !pSeen[p] {
				props = append(props, p)
			}
		}
		sort.Strings(props)
		for _, p := range props {
			bv, okB := bn.Styles[p]
			av, okA := an.Styles[p]
			switch {
			case !okB && okA:
				diffs = append(diffs, CSSRenderDiff{Kind: "added", NodeRef: ref, Property: p, AfterValue: av})
			case okB && !okA:
				diffs = append(diffs, CSSRenderDiff{Kind: "removed", NodeRef: ref, Property: p, BeforeValue: bv})
			case bv != av:
				diffs = append(diffs, CSSRenderDiff{Kind: "changed", NodeRef: ref, Property: p, BeforeValue: bv, AfterValue: av})
			}
		}
	}
	return CSSRenderCompareResult{
		Equal: len(diffs) == 0,
		Diffs: diffs,
	}
}
