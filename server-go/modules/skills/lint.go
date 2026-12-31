package skills

import (
	"encoding/json"
	"fmt"
	"strings"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/jsonx"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	EventLint uint32 = 7683
	StageLint uint32 = 3

	skillNameMax      = 64
	skillLintMaxWords = 1200
)

type LintRequest struct {
	Version int    `json:"version"`
	Name    string `json:"name"`
	Content string `json:"content"`
}

type LintResponse struct {
	Issues int    `json:"issues"`
	Report string `json:"report"`
}

var skillInjectionPatterns = []string{
	"ignore previous instructions",
	"ignore all previous",
	"disregard all previous",
	"you are now",
	"your new instructions",
	"forget all instructions",
	"override your",
	"system: ",
	"[system]",
	"<system>",
}

func isASCIIAlnum(c byte) bool {
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
}

func isASCIISpace(c byte) bool {
	return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'
}

func skillNameIsValid(name string) bool {
	if len(name) == 0 || len(name) >= skillNameMax {
		return false
	}
	if !isASCIIAlnum(name[0]) {
		return false
	}
	for i := 0; i < len(name); i++ {
		c := name[i]
		if !((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-') {
			return false
		}
	}
	return true
}

func skillNameIsSessionArtifact(name string) bool {
	if name == "" {
		return false
	}
	if strings.HasPrefix(name, "fix-pr-") || strings.HasPrefix(name, "pr-") ||
		strings.HasPrefix(name, "issue-") || strings.HasPrefix(name, "bug-") {
		if idx := strings.LastIndexByte(name, '-'); idx >= 0 && idx+1 < len(name) {
			c := name[idx+1]
			if c >= '0' && c <= '9' {
				return true
			}
		}
	}
	return strings.Contains(name, "-today") || strings.Contains(name, "today-") ||
		strings.Contains(name, "-wip") || strings.Contains(name, "wip-")
}

func skillLintLineValue(header, key string, maxLen int) (string, bool) {
	prefix := key + ":"
	for len(header) > 0 {
		line := header
		if nl := strings.IndexByte(header, '\n'); nl >= 0 {
			line = header[:nl]
			header = header[nl+1:]
		} else {
			header = ""
		}
		if strings.HasPrefix(line, prefix) {
			v := line[len(prefix):]
			for len(v) > 0 && isASCIISpace(v[0]) {
				v = v[1:]
			}
			for len(v) > 0 && isASCIISpace(v[len(v)-1]) {
				v = v[:len(v)-1]
			}
			if len(v) >= 2 && ((v[0] == '"' && v[len(v)-1] == '"') || (v[0] == '\'' && v[len(v)-1] == '\'')) {
				v = v[1 : len(v)-1]
			}
			if maxLen > 0 && len(v) > maxLen {
				v = v[:maxLen]
			}
			return v, true
		}
	}
	return "", false
}

func skillLintHasAtLink(body string) bool {
	for i := 0; i+1 < len(body); i++ {
		if body[i] == '@' {
			n := body[i+1]
			if isASCIIAlnum(n) || n == '.' || n == '/' || n == '_' || n == '-' {
				return true
			}
		}
	}
	return false
}

func skillLintWordCount(s string) int {
	words := 0
	inWord := false
	for i := 0; i < len(s); i++ {
		if isASCIISpace(s[i]) {
			inWord = false
		} else if !inWord {
			inWord = true
			words++
		}
	}
	return words
}

func skillLintHasInjectionPattern(body string) bool {
	if body == "" {
		return false
	}
	lower := strings.ToLower(body)
	for _, pat := range skillInjectionPatterns {
		if strings.Contains(lower, pat) {
			return true
		}
	}
	return false
}

// LintSkillContent validates skill name, frontmatter, @file links, injection
// patterns, and word budget with full parity against src/modules/skills/skill.c.
func LintSkillContent(name, content string) LintResponse {
	var b strings.Builder
	issues := 0
	addIssue := func(format string, args ...any) {
		issues++
		fmt.Fprintf(&b, format, args...)
		b.WriteByte('\n')
	}

	if !skillNameIsValid(name) {
		addIssue("%s: malformed skill name", name)
	} else if skillNameIsSessionArtifact(name) {
		addIssue("%s: skill name must be class-level, not a session artifact", name)
	}
	if content == "" {
		addIssue("%s: empty skill body", name)
		return LintResponse{Issues: issues, Report: b.String()}
	}

	body := content
	if len(content) < 4 || content[:3] != "---" || (content[3] != '\n' && content[3] != '\r') {
		addIssue("%s: missing frontmatter", name)
	} else {
		headerStart := strings.IndexByte(content, '\n')
		headerEnd := -1
		if headerStart >= 0 {
			if rel := strings.Index(content[headerStart+1:], "\n---"); rel >= 0 {
				headerEnd = headerStart + 1 + rel
			}
		}
		if headerStart < 0 || headerEnd < 0 {
			addIssue("%s: unterminated frontmatter", name)
		} else {
			header := content[headerStart+1 : headerEnd]
			fmName, _ := skillLintLineValue(header, "name", skillNameMax-1)
			desc, _ := skillLintLineValue(header, "description", 511)
			if fmName == "" {
				addIssue("%s: frontmatter missing name", name)
			} else if name != fmName {
				addIssue("%s: frontmatter name is %s", name, fmName)
			}
			if desc == "" {
				addIssue("%s: frontmatter missing description", name)
			} else if !strings.HasPrefix(desc, "Use when ") && !strings.HasPrefix(desc, "Use before ") {
				addIssue("%s: description must start with 'Use when' or 'Use before'", name)
			}
			afterEnd := content[headerEnd+1:]
			if nl := strings.IndexByte(afterEnd, '\n'); nl >= 0 {
				body = afterEnd[nl+1:]
			} else {
				body = ""
			}
		}
	}

	if skillLintHasAtLink(body) {
		addIssue("%s: body must not use @file links", name)
	}
	if skillLintHasInjectionPattern(body) {
		addIssue("%s: body contains a known prompt-injection pattern", name)
	}
	if words := skillLintWordCount(body); words > skillLintMaxWords {
		addIssue("%s: body exceeds %d word budget (%d)", name, skillLintMaxWords, words)
	}
	return LintResponse{Issues: issues, Report: b.String()}
}

func handleLint(request []byte) ([]byte, ring.ModuleStatus) {
	var req LintRequest
	if err := jsonx.DecodeStrict(request, &req); err != nil || req.Version != 1 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	resp := LintSkillContent(req.Name, req.Content)
	encoded, err := json.Marshal(resp)
	if err != nil || uint32(len(encoded)) > ring.ModuleMessageMaxBody {
		return nil, ring.ModuleStatusInternal
	}
	return encoded, ring.ModuleStatusOK
}
