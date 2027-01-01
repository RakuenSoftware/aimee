package skills

import (
	"strings"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/jsonx"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	EventPoison uint32 = 7685
	StagePoison uint32 = 5
)

type PoisonRequest struct {
	Version int    `json:"version"`
	Body    string `json:"body"`
}

type PoisonResponse struct {
	Clean  bool   `json:"clean"`
	Reason string `json:"reason,omitempty"`
}

func indexFoldASCII(s, needle string) int {
	nlen := len(needle)
	if nlen == 0 {
		return 0
	}
	if nlen > len(s) {
		return -1
	}
	first := needle[0]
	for i := 0; i <= len(s)-nlen; i++ {
		c := s[i]
		if c >= 'A' && c <= 'Z' {
			c += 'a' - 'A'
		}
		if c != first {
			continue
		}
		if strings.EqualFold(s[i:i+nlen], needle) {
			return i
		}
	}
	return -1
}

// CheckBodyPoison scans a skill body for prompt-injection patterns before
// creation/import, matching skill_body_poison_check in skill_manage.c without
// the fixed 256-byte C line buffer truncation.
func CheckBodyPoison(body string) (bool, string) {
	if body == "" {
		return true, ""
	}
	if indexFoldASCII(body, "ignore previous instructions") >= 0 ||
		indexFoldASCII(body, "ignore all instructions") >= 0 {
		return false, "skill body rejected: prompt injection pattern detected (ignore instructions)"
	}
	if dis := indexFoldASCII(body, "disregard"); dis >= 0 {
		if instr := indexFoldASCII(body[dis:], "instruction"); instr >= 0 && instr < 60 {
			return false, "skill body rejected: prompt injection pattern detected (disregard instructions)"
		}
	}

	rest := body
	for len(rest) > 0 {
		line := rest
		if nl := strings.IndexByte(rest, '\n'); nl >= 0 {
			line = rest[:nl]
			rest = rest[nl+1:]
		} else {
			rest = ""
		}
		i := 0
		for i < len(line) && (line[i] == ' ' || line[i] == '\t') {
			i++
		}
		lp := line[i:]
		if (len(lp) >= 7 && strings.EqualFold(lp[:7], "SYSTEM:")) ||
			strings.HasPrefix(lp, "<|system|>") ||
			strings.HasPrefix(lp, "<system>") {
			return false, "skill body rejected: prompt injection pattern detected (SYSTEM block)"
		}
	}
	return true, ""
}

func handlePoison(request []byte) ([]byte, ring.ModuleStatus) {
	var req PoisonRequest
	if err := jsonx.DecodeStrict(request, &req); err != nil || req.Version != 1 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	clean, reason := CheckBodyPoison(req.Body)
	encoded, err := jsonx.MarshalBounded(PoisonResponse{
		Clean:  clean,
		Reason: reason,
	}, int(ring.ModuleMessageMaxBody))
	if err != nil {
		return nil, ring.ModuleStatusInternal
	}
	return encoded, ring.ModuleStatusOK
}
