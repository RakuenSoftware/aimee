package git

import (
	"strings"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/jsonx"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	EventVerifyConfigParse uint32 = 7433
	StageVerifyConfigParse uint32 = 9

	maxVerifySteps   = 16
	maxStepNameBytes = 64
	maxStepCmdBytes  = 512
	maxPathsBytes    = 256
	maxEnvChecks     = 16
	maxYAMLLineBytes = 1024
)

type VerifyConfigParseRequest struct {
	Version int    `json:"version"`
	YAML    string `json:"yaml"`
}

type VerifyConfigStep struct {
	Name         string `json:"name"`
	Run          string `json:"run"`
	After        string `json:"after,omitempty"`
	Paths        string `json:"paths,omitempty"`
	ScopeChanged bool   `json:"scope_changed,omitempty"`
	Tier         string `json:"tier,omitempty"`
}

type VerifyConfigParseResponse struct {
	Configured     bool               `json:"configured"`
	Enforce        bool               `json:"enforce"`
	Incremental    bool               `json:"incremental"`
	AlwaysRunGlobs string             `json:"always_run_globs,omitempty"`
	Incomplete     bool               `json:"incomplete"`
	Steps          []VerifyConfigStep `json:"steps"`
	EnvChecks      []string           `json:"env_checks"`
}

func truncateCString(s string, capBytes int) (string, bool) {
	if capBytes <= 1 {
		return "", len(s) > 0
	}
	if len(s) >= capBytes {
		return s[:capBytes-1], true
	}
	return s, false
}

func trimLeadingSpaces(s string) string {
	return strings.TrimLeft(s, " ")
}

func isQuotedOrBlockScalar(s string) bool {
	if s == "" {
		return false
	}
	switch s[0] {
	case '\'', '"', '|', '>':
		return true
	default:
		return false
	}
}

// ParseVerifyConfig parses a project.yaml payload with parity against
// verify_load_config() and verify_normalize_step_order() in git_verify_config.c.
func ParseVerifyConfig(raw string) VerifyConfigParseResponse {
	resp := VerifyConfigParseResponse{
		Steps:     []VerifyConfigStep{},
		EnvChecks: []string{},
	}

	var inVerify, inSteps, inEnv, pendingName bool
	var pendingStep VerifyConfigStep

	pos := 0
	for pos < len(raw) {
		end := strings.IndexByte(raw[pos:], '\n')
		var line string
		hasNewline := false
		if end >= 0 {
			if end+1 >= maxYAMLLineBytes {
				line = raw[pos : pos+maxYAMLLineBytes-1]
				pos += maxYAMLLineBytes - 1
				resp.Incomplete = true
			} else {
				line = raw[pos : pos+end+1]
				pos += end + 1
				hasNewline = true
			}
		} else {
			if len(raw)-pos >= maxYAMLLineBytes {
				line = raw[pos : pos+maxYAMLLineBytes-1]
				pos += maxYAMLLineBytes - 1
				resp.Incomplete = true
			} else {
				line = raw[pos:]
				pos = len(raw)
			}
		}
		if len(line) == maxYAMLLineBytes-1 && !hasNewline {
			resp.Incomplete = true
		}

		line = strings.TrimRight(line, "\r\n")
		if line == "" || line[0] == '#' {
			continue
		}

		if line[0] != ' ' && line[0] != '\t' {
			switch {
			case strings.HasPrefix(line, "verify:"):
				inVerify, inSteps, inEnv = true, false, false
			case strings.HasPrefix(line, "env_check:"):
				inEnv, inVerify, inSteps = true, false, false
			default:
				inVerify, inSteps, inEnv = false, false, false
			}
			continue
		}

		trimmed := strings.TrimLeft(line, " \t")

		if inVerify {
			switch {
			case strings.HasPrefix(trimmed, "enforce:"):
				val := trimLeadingSpaces(trimmed[len("enforce:"):])
				resp.Enforce = strings.HasPrefix(val, "true")
			case strings.HasPrefix(trimmed, "incremental:"):
				val := trimLeadingSpaces(trimmed[len("incremental:"):])
				resp.Incremental = strings.HasPrefix(val, "true")
			case strings.HasPrefix(trimmed, "always_run_globs:"):
				val := trimLeadingSpaces(trimmed[len("always_run_globs:"):])
				resp.AlwaysRunGlobs, _ = truncateCString(val, maxPathsBytes)
			case strings.HasPrefix(trimmed, "steps:"):
				inSteps = true
			case inSteps:
				switch {
				case strings.HasPrefix(trimmed, "- name:"):
					if pendingName {
						resp.Incomplete = true
					}
					if len(resp.Steps) >= maxVerifySteps {
						resp.Incomplete = true
						pos = len(raw)
						break
					}
					val := trimLeadingSpaces(trimmed[len("- name:"):])
					truncated, over := truncateCString(val, maxStepNameBytes)
					if over || isQuotedOrBlockScalar(val) {
						resp.Incomplete = true
					}
					pendingStep = VerifyConfigStep{Name: truncated}
					pendingName = true
				case strings.HasPrefix(trimmed, "run:") && pendingName:
					val := trimLeadingSpaces(trimmed[len("run:"):])
					truncated, over := truncateCString(val, maxStepCmdBytes)
					if over || isQuotedOrBlockScalar(val) {
						resp.Incomplete = true
					}
					pendingStep.Run = truncated
					resp.Steps = append(resp.Steps, pendingStep)
					pendingStep = VerifyConfigStep{}
					pendingName = false
				case strings.HasPrefix(trimmed, "after:") && len(resp.Steps) > 0:
					val := trimLeadingSpaces(trimmed[len("after:"):])
					truncated, over := truncateCString(val, maxStepNameBytes)
					if over {
						resp.Incomplete = true
					}
					resp.Steps[len(resp.Steps)-1].After = truncated
				case strings.HasPrefix(trimmed, "paths:") && len(resp.Steps) > 0:
					val := trimLeadingSpaces(trimmed[len("paths:"):])
					truncated, over := truncateCString(val, maxPathsBytes)
					if over {
						resp.Incomplete = true
					}
					resp.Steps[len(resp.Steps)-1].Paths = truncated
				case strings.HasPrefix(trimmed, "scope:") && len(resp.Steps) > 0:
					val := trimLeadingSpaces(trimmed[len("scope:"):])
					resp.Steps[len(resp.Steps)-1].ScopeChanged = strings.HasPrefix(val, "changed")
				case strings.HasPrefix(trimmed, "tier:") && len(resp.Steps) > 0:
					val := trimLeadingSpaces(trimmed[len("tier:"):])
					truncated, over := truncateCString(val, maxStepNameBytes)
					if over {
						resp.Incomplete = true
					}
					resp.Steps[len(resp.Steps)-1].Tier = truncated
				case trimmed != "" && trimmed[0] != '#':
					resp.Incomplete = true
				}
			}
		} else if inEnv {
			if strings.HasPrefix(trimmed, "- ") {
				if len(resp.EnvChecks) < maxEnvChecks {
					val := trimLeadingSpaces(trimmed[2:])
					truncated, over := truncateCString(val, maxStepNameBytes)
					if over {
						resp.Incomplete = true
					}
					resp.EnvChecks = append(resp.EnvChecks, truncated)
				} else {
					resp.Incomplete = true
				}
			}
		}
	}

	if pendingName {
		resp.Incomplete = true
	}

	normalizeVerifyStepOrder(resp.Steps)
	resp.Configured = resp.Enforce || len(resp.Steps) > 0 || len(resp.EnvChecks) > 0
	return resp
}

func normalizeVerifyStepOrder(steps []VerifyConfigStep) {
	testStep := ""
	for i := range steps {
		if steps[i].Name == "unit-tests" || steps[i].Name == "test" {
			testStep = steps[i].Name
			break
		}
	}
	if testStep == "" {
		return
	}
	for i := range steps {
		if steps[i].Name == "build-integrity" && steps[i].After == "build" {
			steps[i].After = testStep
		}
	}
}

func handleVerifyConfigParse(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	var req VerifyConfigParseRequest
	if err := jsonx.DecodeStrict(request, &req); err != nil || req.Version != 1 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	encoded, err := jsonx.MarshalBounded(ParseVerifyConfig(req.YAML), int(ring.ModuleMessageMaxBody))
	if err != nil {
		return nil, ring.ModuleStatusInternal
	}
	return encoded, ring.ModuleStatusOK
}
