// Package skills implements the bounded skills-process wire contracts.
package skills

import (
	"strings"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/wire"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	EventKind     uint32 = 7681
	StageContext  uint32 = 1
	EventTrigger  uint32 = 7682
	StageTrigger  uint32 = 2
	requestMagic  uint32 = 0x58435453
	responseMagic uint32 = 0x57454956
	wireVersion   uint32 = 1
	requestLen           = 16
	responseLen          = 8

	triggerRequestMagic  uint32 = 0x51544b53
	triggerResponseMagic uint32 = 0x52544b53
	triggerHeaderLen            = 20
	triggerContentMax           = 100 * 1024
	triggerToolMax              = 255
	triggerSubjectMax           = 1024 * 1024
	triggerResponseLen          = 12
)

func handleContext(request []byte) ([]byte, ring.ModuleStatus) {
	if len(request) != requestLen {
		return nil, ring.ModuleStatusInvalidRequest
	}
	r := wire.NewReader(request, 0)
	if r.U32() != requestMagic || r.U32() != wireVersion {
		return nil, ring.ModuleStatusInvalidRequest
	}
	count := r.I32()
	interval := r.I32()
	w := wire.NewWriter(responseLen)
	w.U32(responseMagic)
	w.BoolU32(interval > 0 && count > 0 && count%interval == 0)
	return w.Buf, ring.ModuleStatusOK
}

func triggerTokenByte(value byte) bool {
	return value >= 'a' && value <= 'z' || value >= 'A' && value <= 'Z' ||
		value >= '0' && value <= '9' || value == '_' || value == '-' || value == '.'
}

func triggerValueContainsToken(value, needle string) bool {
	if needle == "" {
		return false
	}
	for pos := 0; pos < len(value); {
		for pos < len(value) && !triggerTokenByte(value[pos]) {
			pos++
		}
		start := pos
		for pos < len(value) && triggerTokenByte(value[pos]) {
			pos++
		}
		if value[start:pos] == needle {
			return true
		}
	}
	return false
}

func triggerPatternsMatch(value, subject string) bool {
	sawQuoted := false
	for pos := 0; pos < len(value); {
		for pos < len(value) && value[pos] != '\'' && value[pos] != '"' {
			pos++
		}
		if pos == len(value) {
			break
		}
		quote := value[pos]
		pos++
		start := pos
		for pos < len(value) && value[pos] != quote {
			pos++
		}
		if pos > start {
			sawQuoted = true
			end := pos
			if end-start > 127 {
				end = start + 127
			}
			if strings.Contains(subject, value[start:end]) {
				return true
			}
		}
		if pos < len(value) {
			pos++
		}
	}
	if sawQuoted {
		return false
	}
	return triggerValueContainsToken(value, subject)
}

func triggerLineValue(line, prefix string) (string, bool) {
	line = strings.TrimSpace(line)
	if !strings.HasPrefix(line, prefix) {
		return "", false
	}
	return strings.TrimSpace(line[len(prefix):]), true
}

func triggerMatches(content, toolName, subject string) bool {
	if toolName == "" || len(content) < 4 || content[:3] != "---" ||
		(content[3] != '\n' && content[3] != '\r') {
		return false
	}
	headerStart := strings.IndexByte(content, '\n')
	if headerStart < 0 {
		return false
	}
	headerTail := content[headerStart+1:]
	headerEnd := strings.Index(headerTail, "\n---")
	if headerEnd < 0 {
		return false
	}

	inTriggers, sawTriggers := false, false
	sawTool, toolMatch := false, false
	sawPattern, patternMatch := false, false
	for rem := headerTail[:headerEnd]; len(rem) > 0; {
		line := rem
		if nl := strings.IndexByte(rem, '\n'); nl >= 0 {
			line = rem[:nl]
			rem = rem[nl+1:]
		} else {
			rem = ""
		}
		if len(line) == 0 {
			continue
		}
		if line[0] != ' ' && line[0] != '\t' && line[0] != '\r' && line[0] != '\n' && line[0] != '\v' && line[0] != '\f' {
			if strings.HasPrefix(line, "triggers:") {
				inTriggers, sawTriggers = true, true
			} else if inTriggers {
				break
			}
			continue
		}
		if !inTriggers {
			continue
		}
		if value, ok := triggerLineValue(line, "tool:"); ok {
			sawTool = true
			toolMatch = toolMatch || triggerValueContainsToken(value, toolName)
		} else if value, ok := triggerLineValue(line, "arg_pattern:"); ok {
			sawPattern = true
			patternMatch = patternMatch || triggerPatternsMatch(value, subject)
		} else if value, ok := triggerLineValue(line, "path_pattern:"); ok {
			sawPattern = true
			patternMatch = patternMatch || triggerPatternsMatch(value, subject)
		}
	}
	return sawTriggers && (!sawTool || toolMatch) && (!sawPattern || patternMatch)
}

func handleTrigger(request []byte) ([]byte, ring.ModuleStatus) {
	if len(request) < triggerHeaderLen {
		return nil, ring.ModuleStatusInvalidRequest
	}
	r := wire.NewReader(request, 0)
	if r.U32() != triggerRequestMagic || r.U32() != wireVersion {
		return nil, ring.ModuleStatusInvalidRequest
	}
	contentLen := r.Count(triggerContentMax)
	toolLen := r.Count(triggerToolMax)
	subjectLen := r.Count(triggerSubjectMax)
	if r.Bad() || toolLen == 0 || r.Remaining() != contentLen+toolLen+subjectLen {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if !wire.NonzeroText(request[triggerHeaderLen:]) {
		return nil, ring.ModuleStatusInvalidRequest
	}
	match := triggerMatches(r.FixedStr(contentLen), r.FixedStr(toolLen), r.FixedStr(subjectLen))
	w := wire.NewWriter(triggerResponseLen)
	w.U32(triggerResponseMagic)
	w.U32(wireVersion)
	w.BoolU32(match)
	return w.Buf, ring.ModuleStatusOK
}

// Handle serves the bounded review-nudge, trigger-match, skill-lint, skill-eval,
// and skill-poison-check decisions.
func Handle(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if invocation.StageID != StageContext && invocation.StageID != StageTrigger &&
		invocation.StageID != StageLint && invocation.StageID != StageEval &&
		invocation.StageID != StagePoison {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	switch invocation.StageID {
	case StageContext:
		return handleContext(request)
	case StageTrigger:
		return handleTrigger(request)
	case StageLint:
		return handleLint(request)
	case StageEval:
		return handleEval(request)
	default:
		return handlePoison(request)
	}
}
