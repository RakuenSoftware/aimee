package learning

import (
	"encoding/json"
	"fmt"
	"strings"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	EventApproach uint32 = 6150
	StageApproach uint32 = 6

	approachMinTokenLen = 3
	approachMaxTokenLen = 63
	approachTokensLen   = 512

	approachFNVSeedA uint64 = 1469598103934665603
	approachFNVSeedB uint64 = 0x9e3779b97f4a7c15
	approachFNVPrime uint64 = 1099511628211
)

var approachStopwords = map[string]struct{}{
	"and": {}, "are": {}, "also": {}, "but": {}, "did": {}, "for": {}, "from": {},
	"had": {}, "has": {}, "have": {}, "her": {}, "him": {}, "his": {}, "its": {},
	"just": {}, "like": {}, "not": {}, "our": {}, "than": {}, "that": {}, "the": {},
	"them": {}, "then": {}, "there": {}, "they": {}, "this": {}, "was": {}, "were": {},
	"what": {}, "when": {}, "where": {}, "who": {}, "why": {}, "how": {}, "with": {},
	"yes": {}, "your": {},
}

// ApproachRequest is the JSON wire request for StageApproach.
type ApproachRequest struct {
	Version uint32 `json:"version"`
	Op      string `json:"op"`
	Text    string `json:"text,omitempty"`
	OutLen  int    `json:"out_len,omitempty"`
	TokensA string `json:"tokens_a,omitempty"`
	TokensB string `json:"tokens_b,omitempty"`
}

// ApproachResponse is the JSON wire response for StageApproach.
type ApproachResponse struct {
	Version   uint32  `json:"version"`
	Tokens    string  `json:"tokens,omitempty"`
	Signature string  `json:"signature,omitempty"`
	Overlap   float64 `json:"overlap,omitempty"`
}

func isASCIIAlnum(c byte) bool {
	return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
}

func toLowerASCII(c byte) byte {
	if c >= 'A' && c <= 'Z' {
		return c + ('a' - 'A')
	}
	return c
}

// ApproachTokens normalizes free text into a space-separated deduplicated token
// set matching learning_approach_tokens in C byte-for-byte.
func ApproachTokens(text string, outLen int) string {
	if outLen <= 0 || text == "" {
		return ""
	}
	seen := make(map[string]struct{}, 16)
	var out strings.Builder
	var tok [approachMaxTokenLen]byte
	tLen := 0

	flush := func() {
		if tLen >= approachMinTokenLen {
			word := string(tok[:tLen])
			if _, stop := approachStopwords[word]; !stop {
				if _, dup := seen[word]; !dup && out.Len()+tLen+2 < outLen {
					seen[word] = struct{}{}
					if out.Len() > 0 {
						out.WriteByte(' ')
					}
					out.WriteString(word)
				}
			}
		}
		tLen = 0
	}

	for i := 0; i < len(text); i++ {
		c := text[i]
		if isASCIIAlnum(c) {
			if tLen < approachMaxTokenLen {
				tok[tLen] = toLowerASCII(c)
				tLen++
			}
			continue
		}
		flush()
	}
	flush()
	return out.String()
}

func approachFNV1a(basis uint64, s string) uint64 {
	h := basis
	for i := 0; i < len(s); i++ {
		h ^= uint64(s[i])
		h *= approachFNVPrime
	}
	return h
}

// ApproachSignature computes the stable 32-hex dual-seed FNV-1a fingerprint
// matching learning_approach_signature in C byte-for-byte.
func ApproachSignature(text string) string {
	tokens := ApproachTokens(text, approachTokensLen)
	a := approachFNV1a(approachFNVSeedA, tokens)
	b := approachFNV1a(approachFNVSeedB, tokens)
	return fmt.Sprintf("%016x%016x", a, b)
}

func splitApproachSpaceTokens(s string) []string {
	if s == "" {
		return nil
	}
	var out []string
	i := 0
	for i < len(s) {
		for i < len(s) && s[i] == ' ' {
			i++
		}
		if i >= len(s) {
			break
		}
		start := i
		for i < len(s) && s[i] != ' ' {
			i++
		}
		out = append(out, s[start:i])
	}
	return out
}

// ApproachOverlap computes Jaccard overlap |A ∩ B| / |A ∪ B| in O(|A|+|B|)
// time, returning 0.0 when either token set is empty.
func ApproachOverlap(tokensA, tokensB string) float64 {
	if tokensA == "" || tokensB == "" {
		return 0.0
	}
	listA := splitApproachSpaceTokens(tokensA)
	listB := splitApproachSpaceTokens(tokensB)
	if len(listA) == 0 || len(listB) == 0 {
		return 0.0
	}
	setB := make(map[string]struct{}, len(listB))
	for _, tok := range listB {
		setB[tok] = struct{}{}
	}
	inBoth := 0
	for _, tok := range listA {
		if _, ok := setB[tok]; ok {
			inBoth++
		}
	}
	uni := len(listA) + len(listB) - inBoth
	if uni <= 0 {
		return 0.0
	}
	return float64(inBoth) / float64(uni)
}

func handleApproach(request []byte) ([]byte, ring.ModuleStatus) {
	var req ApproachRequest
	if err := json.Unmarshal(request, &req); err != nil || req.Version != 1 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	resp := ApproachResponse{Version: 1}
	switch req.Op {
	case "tokens":
		outLen := req.OutLen
		if outLen <= 0 {
			outLen = approachTokensLen
		}
		resp.Tokens = ApproachTokens(req.Text, outLen)
	case "signature":
		resp.Signature = ApproachSignature(req.Text)
	case "overlap":
		resp.Overlap = ApproachOverlap(req.TokensA, req.TokensB)
	default:
		return nil, ring.ModuleStatusInvalidRequest
	}
	out, err := json.Marshal(resp)
	if err != nil {
		return nil, ring.ModuleStatusInternal
	}
	return out, ring.ModuleStatusOK
}
