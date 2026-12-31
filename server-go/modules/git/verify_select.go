package git

import (
	"encoding/json"
	"strconv"
	"strings"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/jsonx"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	EventVerifySelect uint32 = 7432
	StageVerifySelect uint32 = 8
)

type VerifySelectStep struct {
	Name  string `json:"name"`
	Paths string `json:"paths"`
}

type VerifySelectRequest struct {
	Version        int                `json:"version"`
	ChangedPaths   []string           `json:"changed_paths"`
	AlwaysRunGlobs string             `json:"always_run_globs"`
	StepResults    string             `json:"step_results"`
	Steps          []VerifySelectStep `json:"steps"`
}

type VerifySelectStepDecision struct {
	MatchedPaths string `json:"matched_paths"`
	Skip         bool   `json:"skip"`
}

type VerifySelectResponse struct {
	RunAll bool                       `json:"run_all"`
	Steps  []VerifySelectStepDecision `json:"steps"`
}

// fnmatchZero matches POSIX fnmatch(pattern, s, 0): '*' matches any sequence
// (including '/'), '?' matches any single byte, and '[...]' matches character
// classes (with '!' or '^' negation and a-z ranges).
func fnmatchZero(pattern, s string) bool {
	pi, si := 0, 0
	starP, starS := -1, -1
	for si < len(s) {
		if pi < len(pattern) && pattern[pi] == '*' {
			starP = pi
			starS = si
			pi++
			continue
		}
		if pi < len(pattern) && pattern[pi] == '?' {
			pi++
			si++
			continue
		}
		if pi < len(pattern) && pattern[pi] == '[' {
			if nextP, ok := matchBracketClass(pattern, pi, s[si]); ok {
				pi = nextP
				si++
				continue
			}
		} else if pi < len(pattern) && pattern[pi] == '\\' && pi+1 < len(pattern) {
			if pattern[pi+1] == s[si] {
				pi += 2
				si++
				continue
			}
		} else if pi < len(pattern) && pattern[pi] == s[si] {
			pi++
			si++
			continue
		}
		if starP >= 0 {
			pi = starP + 1
			starS++
			si = starS
			continue
		}
		return false
	}
	for pi < len(pattern) && pattern[pi] == '*' {
		pi++
	}
	return pi == len(pattern)
}

func matchBracketClass(pattern string, start int, ch byte) (int, bool) {
	i := start + 1
	if i >= len(pattern) {
		return 0, false
	}
	negate := false
	if pattern[i] == '!' || pattern[i] == '^' {
		negate = true
		i++
	}
	matched := false
	first := true
	for i < len(pattern) {
		if pattern[i] == ']' && !first {
			if negate {
				return i + 1, !matched
			}
			return i + 1, matched
		}
		first = false
		lo := pattern[i]
		if i+2 < len(pattern) && pattern[i+1] == '-' && pattern[i+2] != ']' {
			hi := pattern[i+2]
			if ch >= lo && ch <= hi {
				matched = true
			}
			i += 3
			continue
		}
		if ch == lo {
			matched = true
		}
		i++
	}
	return 0, false
}

// VerifyPathMatch mirrors verify_path_match in src/modules/git/git_verify_select.c.
func VerifyPathMatch(pattern, path string) bool {
	if pattern == "" || path == "" {
		return false
	}
	if pattern == "**" || pattern == "*" {
		return true
	}
	if len(pattern) > 3 && strings.HasSuffix(pattern, "/**") {
		prefix := pattern[:len(pattern)-3]
		if strings.HasPrefix(path, prefix) {
			if len(path) == len(prefix) || path[len(prefix)] == '/' {
				return true
			}
		}
		return false
	}
	if strings.HasPrefix(pattern, "**/*") {
		suffix := pattern[4:]
		return strings.HasSuffix(path, suffix)
	}
	if fnmatchZero(pattern, path) {
		return true
	}
	if !strings.ContainsRune(pattern, '/') {
		base := path
		if idx := strings.LastIndexByte(path, '/'); idx >= 0 {
			base = path[idx+1:]
		}
		return fnmatchZero(pattern, base)
	}
	return false
}

// VerifyPathListMatches checks a comma-separated pattern list against path.
func VerifyPathListMatches(patterns, path string) bool {
	if patterns == "" || path == "" {
		return false
	}
	for _, raw := range strings.Split(patterns, ",") {
		p := strings.TrimSpace(raw)
		if VerifyPathMatch(p, path) {
			return true
		}
	}
	return false
}

func stepResultLookup(stepResults, name string) (int, bool) {
	if stepResults == "" || name == "" {
		return 0, false
	}
	prefix := name + ":"
	for _, entry := range strings.Split(stepResults, ",") {
		if strings.HasPrefix(entry, prefix) {
			raw := entry[len(prefix):]
			// Match C atoi(): consume optional sign + leading decimal digits.
			i := 0
			if i < len(raw) && (raw[i] == '+' || raw[i] == '-') {
				i++
			}
			startDigits := i
			for i < len(raw) && raw[i] >= '0' && raw[i] <= '9' {
				i++
			}
			if i == startDigits {
				return 0, true
			}
			v, _ := strconv.Atoi(raw[:i])
			return v, true
		}
	}
	return 0, false
}

// SelectVerifySteps computes incremental verify skip verdicts and matched-path
// lists across all configured steps.
func SelectVerifySteps(req VerifySelectRequest) VerifySelectResponse {
	runAll := false
	if req.AlwaysRunGlobs != "" {
		for _, p := range req.ChangedPaths {
			if p != "" && VerifyPathListMatches(req.AlwaysRunGlobs, p) {
				runAll = true
				break
			}
		}
	}
	out := VerifySelectResponse{
		RunAll: runAll,
		Steps:  make([]VerifySelectStepDecision, len(req.Steps)),
	}
	for i, step := range req.Steps {
		var matched []string
		stepChanged := false
		if step.Paths != "" {
			for _, p := range req.ChangedPaths {
				if p != "" && VerifyPathListMatches(step.Paths, p) {
					matched = append(matched, p)
					stepChanged = true
				}
			}
		}
		savedRC, hasSaved := stepResultLookup(req.StepResults, step.Name)
		skip := !runAll && step.Paths != "" && hasSaved && savedRC == 0 && !stepChanged
		out.Steps[i] = VerifySelectStepDecision{
			MatchedPaths: strings.Join(matched, " "),
			Skip:         skip,
		}
	}
	return out
}

func handleVerifySelect(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	var req VerifySelectRequest
	if err := jsonx.DecodeStrict(request, &req); err != nil || req.Version != 1 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	resp := SelectVerifySteps(req)
	encoded, err := json.Marshal(resp)
	if err != nil || uint32(len(encoded)) > ring.ModuleMessageMaxBody {
		return nil, ring.ModuleStatusInternal
	}
	return encoded, ring.ModuleStatusOK
}
