package delegates

import "strings"

// LivenessVerdict summarizes delegate response quality checks owned by the
// delegates module. A single classification pass produces all four flags so
// callers never scan or cross the bus twice for one assistant turn.
type LivenessVerdict struct {
	Empty          bool
	Degenerate     bool
	UnexecutedPlan bool
	PrematureStop  bool
}

var (
	futurePlanIntents = []string{"I'll ", "I will ", "I am going to ", "I'm going to "}
	futurePlanVerbs   = []string{"inspect", "read", "check", "explore", "run", "search"}
	livenessCommands  = []string{
		"aimee ", "./aimee ", "rg ", "grep ", "find ", "fd ", "ls ",
		"sed ", "cat ", "git ", "sqlite3 ", "make ", "cmake ", "python ",
		"python3 ", "dd ", "awk ", "jq ", "head ", "tail ",
	}
	livenessActionVerbs = []string{
		"inspect", "read", "check", "explore", "run",
		"search", "edit", "update", "fix", "test",
		"verify", "build", "write", "create", "modify",
		"refactor", "debug", "implement", "investigate", "apply",
		"patch", "execute", "add", "remove",
	}
	livenessBlockers = []string{
		"blocked by", "i am blocked", "i'm blocked",
		"cannot proceed", "can't proceed", "permission denied",
		"unable to access", "unable to run", "not authorized",
		"missing credentials", "requires human", "human approval",
		"needs your input", "need your decision",
	}
	livenessTrailingPrefixes = []string{
		"i'll now ", "i will now ", "next, i'll ", "next i'll ", "next, i will ",
		"next i will ", "now i'll ", "now, i'll ", "now i will ", "now, i will ",
		"let me now ", "next, let me ", "next let me ", "now let me ", "i am going to ",
		"i'm going to ", "first, i'll ", "first i'll ",
	}
	livenessUserPunts = []string{
		"next, you can run",
		"next you can run",
		"you can now run",
		"you should now run",
		"you will need to finish",
		"you'll need to finish",
		"you will need to implement",
		"you'll need to implement",
		"you will need to update",
		"you'll need to update",
		"remaining steps to complete",
		"left as an exercise",
		"to finish this, you",
		"to complete this, you",
		"please run the tests to verify",
		"would you like me to continue",
		"would you like me to proceed",
		"want me to continue",
		"want me to proceed",
		"shall i continue",
		"shall i proceed",
		"let me know if you want me to",
		"let me know if you'd like me to",
		"if you'd like me to continue",
		"if you want me to continue",
		"waiting on the pr",
		"waiting for the pr",
		"waiting on pr #",
		"waiting for pr #",
		"waiting on ci",
		"waiting for ci",
		"waiting for checks",
		"waiting on checks",
		"waiting for the checks",
		"waiting on the checks",
		"waiting for the build",
		"waiting on the build",
		"waiting for the pipeline",
		"checks are still pending",
		"checks are still running",
		"ci is still running",
		"ci is still pending",
		"i'll wait for",
		"i will wait for",
		"pausing here until",
		"pause here until",
		"standing by until",
		"check back once",
		"report back once",
		"once ci passes",
		"once checks pass",
	}
)

func isASCIISpace(b byte) bool {
	return b == ' ' || b == '\t' || b == '\n' || b == '\r' || b == '\v' || b == '\f'
}

func isASCIIAlpha(b byte) bool {
	return (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z')
}

func isASCIIDigit(b byte) bool {
	return b >= '0' && b <= '9'
}

func isASCIIAlnum(b byte) bool {
	return isASCIIAlpha(b) || isASCIIDigit(b)
}

func trimASCIISpace(s string) string {
	start := 0
	for start < len(s) && isASCIISpace(s[start]) {
		start++
	}
	end := len(s)
	for end > start && isASCIISpace(s[end-1]) {
		end--
	}
	return s[start:end]
}

func containsAnyCI(lower string, needles []string) bool {
	for _, needle := range needles {
		if strings.Contains(lower, needle) {
			return true
		}
	}
	return false
}

func hasAnyPrefix(s string, prefixes []string) bool {
	for _, prefix := range prefixes {
		if strings.HasPrefix(s, prefix) {
			return true
		}
	}
	return false
}

func isToolMarkupLine(line string) bool {
	trimmed := trimASCIISpace(line)
	if trimmed == "" {
		return false
	}
	switch trimmed {
	case "</tool_call>", "</function>", "</parameter>", "</invoke>", "[TOOL_CALL]", "[/TOOL_CALL]":
		return true
	}
	return hasAnyPrefix(trimmed, []string{
		"<tool_call", "<function=", "<parameter", "<invoke", "<|channel>call:", "[TOOL_CALLS]",
	})
}

func isDiffFragmentLine(line string) bool {
	trimmed := trimASCIISpace(line)
	return len(trimmed) > 1 && (trimmed[0] == '+' || trimmed[0] == '-')
}

func isProseLine(line string) bool {
	words := 0
	inWord := false
	wordLen := 0
	hasSpace := false
	for i := 0; i < len(line); i++ {
		ch := line[i]
		if isASCIISpace(ch) {
			hasSpace = true
		}
		if isASCIIAlpha(ch) {
			if !inWord {
				inWord = true
				wordLen = 0
			}
			wordLen++
		} else {
			if inWord && wordLen >= 2 {
				words++
			}
			inWord = false
			wordLen = 0
		}
	}
	if inWord && wordLen >= 2 {
		words++
	}
	return hasSpace && words >= 3
}

func isBareDollarCall(trimmed string) bool {
	if !strings.HasPrefix(trimmed, "$") {
		return false
	}
	i := 1
	for i < len(trimmed) && (isASCIIAlnum(trimmed[i]) || trimmed[i] == '_' || trimmed[i] == '-') {
		i++
	}
	if i <= 1 || i >= len(trimmed) || trimmed[i] != '{' {
		return false
	}
	closeIdx := strings.LastIndexByte(trimmed[i+1:], '}')
	if closeIdx < 0 {
		return false
	}
	rest := trimmed[i+1+closeIdx+1:]
	return trimASCIISpace(rest) == ""
}

func hasLeakedToolCall(trimmed string) bool {
	if strings.Contains(trimmed, "[TOOL_CALL]") && strings.Contains(trimmed, "[/TOOL_CALL]") {
		return true
	}
	tc := strings.Index(trimmed, "<tool_call>")
	if tc < 0 {
		return false
	}
	body := trimmed[tc+len("<tool_call>"):]
	if end := strings.Index(body, "</tool_call>"); end >= 0 {
		if strings.IndexByte(body[:end], '{') >= 0 {
			return true
		}
	}
	return strings.HasPrefix(trimASCIISpace(body), "<function=")
}

// ClassifyLiveness evaluates empty, degenerate, unexecuted tool-plan, and
// premature-stop signals on a delegate's final response text.
func ClassifyLiveness(content string) LivenessVerdict {
	trimmed := trimASCIISpace(content)
	if trimmed == "" {
		return LivenessVerdict{Empty: true, Degenerate: true}
	}

	var v LivenessVerdict
	if isBareDollarCall(trimmed) || hasLeakedToolCall(trimmed) {
		v.Degenerate = true
	}

	var seen [256]bool
	signal, alpha, digit, punctuation, nonspace, uniqueNonspace := 0, 0, 0, 0, 0, 0
	repeatedQuoteLines, toolMarkupLines, diffFragmentLines, degenProseLines := 0, 0, 0, 0

	lowerContent := strings.ToLower(content)
	blocked := containsAnyCI(lowerContent, livenessBlockers)
	futureIntent, fenced, commandLines, planProseLines := false, 0, 0, 0
	inFence, hasUserPunt := false, false
	lastProseLower := ""

	for pos := 0; pos <= len(content); {
		nl := strings.IndexByte(content[pos:], '\n')
		var rawLine string
		var nextPos int
		if nl < 0 {
			rawLine = content[pos:]
			nextPos = len(content) + 1
		} else {
			rawLine = content[pos : pos+nl]
			nextPos = pos + nl + 1
		}

		for i := 0; i < len(rawLine); i++ {
			ch := rawLine[i]
			if isASCIIAlnum(ch) {
				signal++
				if isASCIIAlpha(ch) {
					alpha++
				} else {
					digit++
				}
			} else if !isASCIISpace(ch) {
				punctuation++
			}
			if !isASCIISpace(ch) {
				nonspace++
				if !seen[ch] {
					seen[ch] = true
					uniqueNonspace++
				}
			}
		}

		line := trimASCIISpace(rawLine)
		isMarkup := isToolMarkupLine(line)
		isDiff := isDiffFragmentLine(line)
		isProse := isProseLine(line)
		if isMarkup {
			toolMarkupLines++
		}
		if isDiff {
			diffFragmentLines++
		}
		if !isMarkup && !isDiff && isProse {
			degenProseLines++
		}
		if len(line) == 1 && (line[0] == '"' || line[0] == '\'' || line[0] == '`') {
			repeatedQuoteLines++
		}

		if strings.HasPrefix(line, "```") {
			inFence = !inFence
			if inFence {
				fenced++
			}
		} else if inFence {
			if hasAnyPrefix(line, livenessCommands) {
				commandLines++
			}
		} else if line != "" {
			lineLower := strings.ToLower(line)
			if hasAnyPrefix(line, futurePlanIntents) && containsAnyCI(lineLower, futurePlanVerbs) {
				futureIntent = true
			}
			if !blocked && containsAnyCI(lineLower, livenessUserPunts) {
				hasUserPunt = true
			}
			if isProse {
				planProseLines++
				lastProseLower = lineLower
			}
		}

		pos = nextPos
	}

	if !v.Degenerate {
		switch {
		case signal == 0 && punctuation > 0:
			v.Degenerate = true
		case toolMarkupLines >= 2 && degenProseLines == 0:
			v.Degenerate = true
		case diffFragmentLines >= 2 && degenProseLines == 0:
			v.Degenerate = true
		case repeatedQuoteLines >= 8 && signal < 8:
			v.Degenerate = true
		case alpha == 0 && digit > 0 && punctuation > 0 && nonspace >= 32:
			v.Degenerate = true
		case nonspace >= 64 && uniqueNonspace <= 4:
			v.Degenerate = true
		}
	}

	v.UnexecutedPlan = futureIntent && fenced > 0 && commandLines > 0 && planProseLines <= 2
	if v.UnexecutedPlan {
		v.PrematureStop = true
	} else if !blocked {
		if hasUserPunt {
			v.PrematureStop = true
		} else if lastProseLower != "" &&
			hasAnyPrefix(lastProseLower, livenessTrailingPrefixes) &&
			containsAnyCI(lastProseLower, livenessActionVerbs) {
			v.PrematureStop = true
		}
	}
	return v
}
