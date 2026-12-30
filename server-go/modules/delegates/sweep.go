package delegates

import (
	"encoding/json"
	"fmt"
	"strings"
)

type SweepCallerHit struct {
	FilePath string `json:"file_path"`
	Caller   string `json:"caller"`
}

type SweepEdges struct {
	CallerCount   int  `json:"caller_count"`
	DistinctFiles int  `json:"distinct_files"`
	SharedState   int  `json:"shared_state"`
	CommonCaller  bool `json:"common_caller"`
}

type SweepScoreCfg struct {
	MinCallers           int `json:"min_callers"`
	MinDistinctFiles     int `json:"min_distinct_files"`
	SharedStateTolerance int `json:"shared_state_tolerance"`
}

type SweepCandidate struct {
	SeamFile       string `json:"seam_file"`
	SeamSymbol     string `json:"seam_symbol"`
	ClaimedCallers int    `json:"claimed_callers"`
	Rationale      string `json:"rationale,omitempty"`
}

// SweepEdgesFromCallers computes caller-count, distinct-file, and common-caller
// independence metrics matching src/server/sweep/sweep_score.c.
func SweepEdgesFromCallers(callers []SweepCallerHit, blastDeps int) SweepEdges {
	if blastDeps < 0 {
		blastDeps = 0
	}
	if len(callers) == 0 {
		return SweepEdges{SharedState: blastDeps}
	}
	files := make(map[string]struct{}, len(callers))
	namedCallers := make(map[string]struct{}, len(callers))
	named := 0
	for _, c := range callers {
		files[c.FilePath] = struct{}{}
		if c.Caller != "" {
			named++
			namedCallers[c.Caller] = struct{}{}
		}
	}
	return SweepEdges{
		CallerCount:   len(callers),
		DistinctFiles: len(files),
		SharedState:   blastDeps,
		CommonCaller:  named == len(callers) && len(namedCallers) == 1 && len(callers) > 1,
	}
}

// SweepScore evaluates the mechanical seam deletion test ("reject" | "worth" | "strong").
func SweepScore(e SweepEdges, cfg SweepScoreCfg) (string, string) {
	if cfg.MinCallers <= 0 {
		cfg.MinCallers = 3
	}
	if cfg.MinDistinctFiles <= 0 {
		cfg.MinDistinctFiles = 2
	}
	if cfg.SharedStateTolerance < 0 {
		cfg.SharedStateTolerance = 1
	}
	if e.CallerCount < cfg.MinCallers {
		return "reject", fmt.Sprintf("only %d caller(s), need >=%d", e.CallerCount, cfg.MinCallers)
	}
	if e.CommonCaller {
		return "worth", "callers not independent (common upstream)"
	}
	if e.DistinctFiles < cfg.MinDistinctFiles {
		return "worth", fmt.Sprintf("callers in only %d file(s), need >=%d (single-file inflation)",
			e.DistinctFiles, cfg.MinDistinctFiles)
	}
	if e.SharedState > cfg.SharedStateTolerance {
		return "worth", fmt.Sprintf("%d shared deps > tolerance %d (over-coupled)",
			e.SharedState, cfg.SharedStateTolerance)
	}
	return "strong", fmt.Sprintf("%d independent callers across %d files, shared<=%d",
		e.CallerCount, e.DistinctFiles, cfg.SharedStateTolerance)
}

// SweepParseCandidates extracts seam candidates from raw or fenced JSON output.
func SweepParseCandidates(text string, max int) ([]SweepCandidate, bool) {
	if max <= 0 {
		return nil, false
	}
	var doc struct {
		Candidates []SweepCandidate `json:"candidates"`
	}
	if err := json.Unmarshal([]byte(text), &doc); err != nil {
		a := strings.IndexByte(text, '{')
		b := strings.LastIndexByte(text, '}')
		if a < 0 || b < a {
			return nil, false
		}
		if err := json.Unmarshal([]byte(text[a:b+1]), &doc); err != nil {
			return nil, false
		}
	}
	if doc.Candidates == nil {
		return nil, false
	}
	out := make([]SweepCandidate, 0, min(len(doc.Candidates), max))
	for _, c := range doc.Candidates {
		if len(out) >= max {
			break
		}
		if c.SeamFile == "" || c.SeamSymbol == "" {
			continue
		}
		if c.ClaimedCallers < 0 {
			c.ClaimedCallers = 0
		}
		out = append(out, c)
	}
	return out, true
}

// SweepSeamKey builds the canonical exclusion key or "" when incomplete.
func SweepSeamKey(seamFile, seamSymbol string) string {
	if seamFile == "" || seamSymbol == "" {
		return ""
	}
	return seamFile + ":" + seamSymbol
}

// SweepPathSafe rejects empty, absolute, non-ASCII/shell-meta, or ".." paths.
func SweepPathSafe(p string) bool {
	if p == "" || p[0] == '/' {
		return false
	}
	for i := 0; i < len(p); i++ {
		c := p[i]
		ok := (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
			c == '.' || c == '_' || c == '-' || c == '/'
		if !ok {
			return false
		}
		if c == '.' && (i == 0 || p[i-1] == '/') {
			if i+1 < len(p) && p[i+1] == '.' && (i+2 == len(p) || p[i+2] == '/') {
				return false
			}
		}
	}
	return true
}

func sweepGlobMatch(p, glob string) bool {
	if p == "" || glob == "" {
		return false
	}
	if strings.HasSuffix(glob, "/**") {
		prefix := glob[:len(glob)-3]
		return strings.HasPrefix(p, prefix) && (len(p) == len(prefix) || p[len(prefix)] == '/')
	}
	if strings.HasSuffix(glob, "*") {
		return strings.HasPrefix(p, glob[:len(glob)-1])
	}
	return p == glob
}

// SweepPathAllowed reports whether p matches any scope glob.
func SweepPathAllowed(p string, globs []string) bool {
	for _, g := range globs {
		if sweepGlobMatch(p, g) {
			return true
		}
	}
	return false
}

// SweepPartition groups sorted paths by parent directory with a per-area cap.
func SweepPartition(paths []string, maxFilesPerArea int) ([]int, int, bool) {
	if maxFilesPerArea <= 0 {
		return nil, 0, false
	}
	areas := make([]int, len(paths))
	area := -1
	count := 0
	cur := ""
	for i, p := range paths {
		dir := ""
		if idx := strings.LastIndexByte(p, '/'); idx >= 0 {
			dir = p[:idx]
		}
		if area < 0 || dir != cur || count >= maxFilesPerArea {
			area++
			cur = dir
			count = 0
		}
		areas[i] = area
		count++
	}
	return areas, area + 1, true
}
