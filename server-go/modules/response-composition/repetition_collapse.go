package responsecomposition

import (
	"bytes"
	"errors"
	"math"
	"strings"
	"unicode"
)

// BlockKind mirrors canonical IR block types (AIMEE_BLK_TEXT vs AIMEE_BLK_THINKING).
type BlockKind string

const (
	BlockText     BlockKind = "text"
	BlockThinking BlockKind = "thinking"
)

// GuardrailMode controls how the streaming repetition-collapse guardrail acts.
type GuardrailMode string

const (
	ModeOff      GuardrailMode = "off"
	ModeObserve  GuardrailMode = "observe"
	ModeTruncate GuardrailMode = "truncate"
	ModeResample GuardrailMode = "resample"
)

// StopDetailHeader is the Aimee-owned HTTP header carrying collapse cause without
// inventing any non-standard wire stop_reason enum.
const (
	StopDetailHeader = "x-aimee-stop-detail"
	StopDetailValue  = "repetition_collapse"
)

// StopReasonMapping holds the pinned standard wire stop reasons for both
// Anthropic Messages and OpenAI Chat/Responses protocols.
type StopReasonMapping struct {
	Anthropic string `json:"anthropic"`
	OpenAI    string `json:"openai"`
	Detail    string `json:"stop_detail"`
}

// PinnedStopReason returns the deterministic §2 wire stop-reason mapping.
func PinnedStopReason(block BlockKind, visibleTextStarted bool) StopReasonMapping {
	if block == BlockThinking && visibleTextStarted {
		return StopReasonMapping{
			Anthropic: "end_turn",
			OpenAI:    "stop",
			Detail:    StopDetailValue,
		}
	}
	return StopReasonMapping{
		Anthropic: "max_tokens",
		OpenAI:    "length",
		Detail:    StopDetailValue,
	}
}

// CollapseConfig configures the streaming collapse detector and guardrail.
// All features are default-off until explicitly enabled and promotion-gated.
type CollapseConfig struct {
	Enabled            bool          `json:"enabled"`
	Mode               GuardrailMode `json:"mode"`
	WindowBytes        int           `json:"window_bytes"`
	MinSpanBytes       int           `json:"min_span_bytes"`
	MinRepeats         int           `json:"min_repeats"`
	HoldbackBytes      int           `json:"holdback_bytes"`
	ThinkingThreshold  float64       `json:"thinking_threshold"`
	TextThreshold      float64       `json:"text_threshold"`
	EnableSemanticRung bool          `json:"enable_semantic_rung"`
	ResampleEnabled    bool          `json:"resample_enabled"`
	ResampleMaxRetries int           `json:"resample_max_retries"`
	ResampleExtraCap   int           `json:"resample_extra_token_cap"`
	ResampleTempStep   float64       `json:"resample_temp_step"`
	ResampleMaxTemp    float64       `json:"resample_max_temp"`
	ResampleRepPenalty float64       `json:"resample_repetition_penalty"`
	ResampleMinP       float64       `json:"resample_min_p"`
}

// DefaultCollapseConfig returns the conservative default-off v1 configuration.
func DefaultCollapseConfig() CollapseConfig {
	return CollapseConfig{
		Enabled:            false,
		Mode:               ModeOff,
		WindowBytes:        4096,
		MinSpanBytes:       60,
		MinRepeats:         4,
		HoldbackBytes:      384,
		ThinkingThreshold:  0.80,
		TextThreshold:      0.90,
		EnableSemanticRung: false,
		ResampleEnabled:    false,
		ResampleMaxRetries: 2,
		ResampleExtraCap:   512,
		ResampleTempStep:   0.25,
		ResampleMaxTemp:    1.0,
		ResampleRepPenalty: 1.15,
		ResampleMinP:       0.05,
	}
}

// Validate checks bounds on CollapseConfig and fails closed on invalid settings.
func (c CollapseConfig) Validate() error {
	switch c.Mode {
	case "", ModeOff, ModeObserve, ModeTruncate, ModeResample:
	default:
		return errors.New("invalid repetition-collapse mode")
	}
	if c.WindowBytes < 256 || c.WindowBytes > 65536 {
		return errors.New("window_bytes must be in [256, 65536]")
	}
	if c.MinSpanBytes < 16 || c.MinSpanBytes*c.MinRepeats > c.WindowBytes {
		return errors.New("min_span_bytes * min_repeats must fit within window_bytes")
	}
	if c.MinRepeats < 2 || c.MinRepeats > 32 {
		return errors.New("min_repeats must be in [2, 32]")
	}
	if c.HoldbackBytes < 0 || c.HoldbackBytes > c.WindowBytes {
		return errors.New("holdback_bytes must be in [0, window_bytes]")
	}
	if c.ThinkingThreshold < 0 || c.ThinkingThreshold > 1 || c.TextThreshold < 0 || c.TextThreshold > 1 {
		return errors.New("block thresholds must be in [0, 1]")
	}
	if c.ResampleMaxRetries < 0 || c.ResampleMaxRetries > 4 {
		return errors.New("resample_max_retries must be in [0, 4]")
	}
	if c.ResampleExtraCap < 0 {
		return errors.New("resample_extra_token_cap must be non-negative")
	}
	return nil
}

// CollapseSignal describes a detected repetition collapse and its refined loop boundary.
type CollapseSignal struct {
	Fired           bool    `json:"fired"`
	Rung            string  `json:"rung,omitempty"` // "verbatim" or "semantic"
	Severity        float64 `json:"severity"`
	PeriodBytes     int     `json:"period_bytes,omitempty"`
	Repeats         int     `json:"repeats,omitempty"`
	LoopStartOffset int64   `json:"loop_start_offset,omitempty"`
	LoopSpan        string  `json:"loop_span,omitempty"`
}

// CollapseDetector is a pure, re-entrant, bounded-window streaming detector.
type CollapseDetector struct {
	cfg          CollapseConfig
	window       []byte
	windowStart  int64 // stream byte offset of window[0]
	totalBytes   int64
	inFence      bool
	fenceLineBuf []byte
}

// NewCollapseDetector constructs a detector with validated bounded configuration.
func NewCollapseDetector(cfg CollapseConfig) (*CollapseDetector, error) {
	if err := cfg.Validate(); err != nil {
		return nil, err
	}
	return &CollapseDetector{
		cfg:    cfg,
		window: make([]byte, 0, cfg.WindowBytes),
	}, nil
}

// Feed appends delta bytes to the bounded rolling window and evaluates collapse
// in strictly O(window) time independent of total generation length.
func (d *CollapseDetector) Feed(delta []byte) CollapseSignal {
	if len(delta) == 0 {
		return CollapseSignal{}
	}
	d.updateFenceState(delta)
	d.totalBytes += int64(len(delta))

	if len(delta) >= d.cfg.WindowBytes {
		tail := delta[len(delta)-d.cfg.WindowBytes:]
		d.window = append(d.window[:0], tail...)
		d.windowStart = d.totalBytes - int64(len(d.window))
	} else {
		need := len(d.window) + len(delta) - d.cfg.WindowBytes
		if need > 0 {
			copy(d.window, d.window[need:])
			d.window = d.window[:len(d.window)-need]
			d.windowStart += int64(need)
		}
		d.window = append(d.window, delta...)
	}

	if d.inFence {
		return CollapseSignal{}
	}

	if sig := d.detectVerbatim(); sig.Fired {
		return sig
	}
	if d.cfg.EnableSemanticRung {
		return d.detectSemanticScaffold()
	}
	return CollapseSignal{}
}

func (d *CollapseDetector) updateFenceState(delta []byte) {
	for _, b := range delta {
		if b == '\n' {
			line := strings.TrimSpace(string(d.fenceLineBuf))
			if strings.HasPrefix(line, "```") || strings.HasPrefix(line, "~~~") {
				d.inFence = !d.inFence
			}
			d.fenceLineBuf = d.fenceLineBuf[:0]
			continue
		}
		if len(d.fenceLineBuf) < 64 {
			d.fenceLineBuf = append(d.fenceLineBuf, b)
		}
	}
}

// detectVerbatim uses an O(window) prefix-function (KMP) pass on the reversed
// window to find any trailing periodic span of length >= MinSpanBytes repeating
// >= MinRepeats times back-to-back, then refines LoopStartOffset backward.
func (d *CollapseDetector) detectVerbatim() CollapseSignal {
	n := len(d.window)
	minSpan := d.cfg.MinSpanBytes
	minRep := d.cfg.MinRepeats
	if n < minSpan*minRep {
		return CollapseSignal{}
	}

	// Build reversed view and compute KMP prefix function in O(n).
	rev := make([]byte, n)
	for i := 0; i < n; i++ {
		rev[i] = d.window[n-1-i]
	}
	pi := make([]int, n)
	for i := 1; i < n; i++ {
		j := pi[i-1]
		for j > 0 && rev[i] != rev[j] {
			j = pi[j-1]
		}
		if rev[i] == rev[j] {
			j++
		}
		pi[i] = j
	}

	// Check every prefix length L of rev (which corresponds to suffix of d.window).
	// A string of length L has smallest period p = L - pi[L-1]. If p >= minSpan and
	// L/p >= minRep (with exact repetition over at least minRep*p bytes), we have
	// an unambiguous verbatim periodic tail.
	bestPeriod := 0
	bestRepeats := 0
	bestTailLen := 0
	for L := minSpan * minRep; L <= n; L++ {
		p := L - pi[L-1]
		if p < minSpan || p*minRep > L {
			continue
		}
		reps := L / p
		if reps < minRep {
			continue
		}
		// Require full exact multiples of p at the tail (L == reps*p) or exact suffix match.
		cover := reps * p
		if cover > bestTailLen {
			span := d.window[n-p:]
			if isAllowedStructuralRepeat(span) {
				continue
			}
			bestPeriod = p
			bestRepeats = reps
			bestTailLen = cover
		}
	}
	if bestPeriod == 0 {
		return CollapseSignal{}
	}

	// Boundary refinement: walk back to the earliest byte where the periodic span starts.
	loopStartInWindow := n - bestTailLen
	for loopStartInWindow > 0 {
		prevIdx := loopStartInWindow - 1
		if d.window[prevIdx] == d.window[prevIdx+bestPeriod] {
			loopStartInWindow--
		} else {
			break
		}
	}
	// First repeat begins at the start of the second copy of the period (the deciding boundary),
	// while loopStartInWindow marks the start of the first copy. Cutting before the second copy
	// preserves one coherent copy when it ends on a clean boundary, or before the first repeat.
	firstRepeatInWindow := loopStartInWindow + bestPeriod
	if firstRepeatInWindow > n {
		firstRepeatInWindow = loopStartInWindow
	}

	spanBytes := d.window[loopStartInWindow : loopStartInWindow+bestPeriod]
	if isAllowedStructuralRepeat(spanBytes) {
		return CollapseSignal{}
	}

	severity := math.Min(1.0, 0.90+0.025*float64(bestRepeats-minRep))
	if bestPeriod >= minSpan*2 {
		severity = math.Min(1.0, severity+0.05)
	}
	return CollapseSignal{
		Fired:           true,
		Rung:            "verbatim",
		Severity:        severity,
		PeriodBytes:     bestPeriod,
		Repeats:         bestRepeats,
		LoopStartOffset: d.windowStart + int64(firstRepeatInWindow),
		LoopSpan:        string(spanBytes),
	}
}

// detectSemanticScaffold is the gated Rung 2 scaffold (disabled by default in v1).
func (d *CollapseDetector) detectSemanticScaffold() CollapseSignal {
	norm := normalizeSemanticWindow(d.window)
	minSpan := d.cfg.MinSpanBytes
	minRep := d.cfg.MinRepeats
	if len(norm) < minSpan*minRep {
		return CollapseSignal{}
	}
	tmpCfg := d.cfg
	tmpCfg.EnableSemanticRung = false
	sub := &CollapseDetector{cfg: tmpCfg, window: norm, windowStart: d.windowStart, totalBytes: d.totalBytes}
	sig := sub.detectVerbatim()
	if !sig.Fired {
		return CollapseSignal{}
	}
	sig.Rung = "semantic"
	sig.Severity = math.Min(sig.Severity, 0.85)
	return sig
}

func normalizeSemanticWindow(raw []byte) []byte {
	var out bytes.Buffer
	out.Grow(len(raw))
	lastSpace := false
	for _, r := range string(raw) {
		if unicode.IsSpace(r) {
			if !lastSpace {
				out.WriteByte(' ')
				lastSpace = true
			}
			continue
		}
		if strings.ContainsRune(".,;:!?", r) {
			continue
		}
		out.WriteRune(unicode.ToLower(r))
		lastSpace = false
	}
	return out.Bytes()
}

// isAllowedStructuralRepeat suppresses false positives on legitimate repeating
// structures: markdown tables, enumerated/bulleted lists, JSON arrays, fenced
// code, ASCII art/separator rules, and repetitive code declarations.
func isAllowedStructuralRepeat(span []byte) bool {
	text := string(span)
	trimmed := strings.TrimSpace(text)
	if trimmed == "" {
		return true
	}

	// 1. ASCII art / horizontal divider rules (mostly punctuation/box-drawing/spaces).
	alphaNum := 0
	nonSpace := 0
	for _, r := range trimmed {
		if unicode.IsSpace(r) {
			continue
		}
		nonSpace++
		if unicode.IsLetter(r) || unicode.IsDigit(r) {
			alphaNum++
		}
	}
	if nonSpace > 0 && float64(alphaNum)/float64(nonSpace) < 0.25 {
		return true
	}

	lines := strings.Split(trimmed, "\n")
	tableLines := 0
	listLines := 0
	jsonLines := 0
	codeLines := 0
	nonEmpty := 0
	for _, rawLine := range lines {
		line := strings.TrimSpace(rawLine)
		if line == "" {
			continue
		}
		nonEmpty++
		if strings.HasPrefix(line, "|") && strings.HasSuffix(line, "|") && strings.Count(line, "|") >= 2 {
			tableLines++
		}
		if strings.HasPrefix(line, "- ") || strings.HasPrefix(line, "* ") || isNumberedListLine(line) {
			listLines++
		}
		if (strings.HasPrefix(line, "{") && strings.Contains(line, "\":")) ||
			(strings.HasPrefix(line, "\"") && strings.Contains(line, "\":")) ||
			strings.HasPrefix(line, "[") && strings.HasSuffix(line, "],") {
			jsonLines++
		}
		if strings.HasPrefix(line, "case ") || strings.HasPrefix(line, "func ") ||
			strings.HasPrefix(line, "import ") || strings.HasPrefix(line, "#include ") ||
			strings.HasPrefix(line, "public ") || strings.HasPrefix(line, "private ") ||
			strings.HasPrefix(line, "assert(") || strings.HasPrefix(line, "expect(") ||
			strings.HasSuffix(line, ";") {
			codeLines++
		}
	}
	if nonEmpty == 0 {
		return true
	}
	// If the majority of lines in the repeating span are structural delimiters
	// (table rows, list items, JSON records, or code statements), suppress.
	if tableLines*2 >= nonEmpty || listLines*2 >= nonEmpty || jsonLines*2 >= nonEmpty || codeLines*2 >= nonEmpty {
		return true
	}
	if strings.Contains(text, "```") || strings.Contains(text, "~~~") {
		return true
	}
	return false
}

func isNumberedListLine(line string) bool {
	i := 0
	for i < len(line) && line[i] >= '0' && line[i] <= '9' {
		i++
	}
	if i == 0 || i+1 >= len(line) {
		return false
	}
	return (line[i] == '.' || line[i] == ')') && line[i+1] == ' '
}

// LastSentenceBoundary returns the exclusive byte index inside buf of the last
// coherent sentence/segment boundary at or before limit. Returns 0 if no
// boundary exists in range.
func LastSentenceBoundary(buf []byte, limit int) int {
	if limit > len(buf) {
		limit = len(buf)
	}
	if limit <= 0 {
		return 0
	}
	for i := limit - 1; i >= 0; i-- {
		b := buf[i]
		if b == '\n' {
			return i + 1
		}
		if b == '.' || b == '!' || b == '?' {
			if i+1 == limit || buf[i+1] == ' ' || buf[i+1] == '\t' || buf[i+1] == '\n' || buf[i+1] == '\r' {
				return i + 1
			}
		}
	}
	return 0
}

// ResampleRequest captures standard, provider-neutral sampling escalation
// parameters for bounded mid-turn continuation (never logit access).
type ResampleRequest struct {
	Temperature       float64 `json:"temperature"`
	RepetitionPenalty float64 `json:"repetition_penalty,omitempty"`
	MinP              float64 `json:"min_p,omitempty"`
	StopSequence      string  `json:"stop_sequence"`
	MaxTokens         int     `json:"max_tokens"`
	Attempt           int     `json:"attempt"`
}

// Directive is returned by CollapseGuardrail.Step for each streamed delta.
type Directive struct {
	Emit               []byte             `json:"emit,omitempty"`
	Action             string             `json:"action"` // "flush", "observe", "truncate", "resample"
	Stop               bool               `json:"stop"`
	StopReason         *StopReasonMapping `json:"stop_reason,omitempty"`
	Resample           *ResampleRequest   `json:"resample,omitempty"`
	Signal             CollapseSignal     `json:"signal"`
	DroppedHoldbackTok int                `json:"dropped_holdback_tokens,omitempty"`
	PostDetectionTok   int                `json:"post_detection_tokens,omitempty"`
}

// CollapseGuardrail wraps CollapseDetector with the bounded holdback buffer and
// deterministic observe / truncate / resample state machine for one turn.
type CollapseGuardrail struct {
	cfg                 CollapseConfig
	detector            *CollapseDetector
	holdback            []byte
	emittedOffset       int64
	visibleTextStarted  bool
	observedCollapsed   bool
	postDetectBytes     int
	resampleAttempts    int
	resampleTokensSpent int
	stopped             bool
	requestedTemp       float64
	remainingMaxTokens  int
}

// NewCollapseGuardrail creates a per-turn streaming guardrail.
func NewCollapseGuardrail(cfg CollapseConfig, requestedTemp float64, maxTokens int) (*CollapseGuardrail, error) {
	det, err := NewCollapseDetector(cfg)
	if err != nil {
		return nil, err
	}
	return &CollapseGuardrail{
		cfg:                cfg,
		detector:           det,
		requestedTemp:      requestedTemp,
		remainingMaxTokens: maxTokens,
	}, nil
}

func estimateTokens(byteCount int) int {
	if byteCount <= 0 {
		return 0
	}
	return (byteCount + 3) / 4
}

// Step processes one streamed delta from a block and returns the bytes safe to
// emit plus any intervention directive.
func (g *CollapseGuardrail) Step(block BlockKind, delta []byte) Directive {
	if g.stopped {
		return Directive{Action: "truncate", Stop: true}
	}
	if !g.cfg.Enabled || g.cfg.Mode == ModeOff || g.cfg.Mode == "" {
		if block == BlockText && len(delta) > 0 {
			g.visibleTextStarted = true
		}
		g.emittedOffset += int64(len(delta))
		return Directive{Emit: append([]byte(nil), delta...), Action: "flush"}
	}

	if block == BlockText && len(delta) > 0 {
		g.visibleTextStarted = true
	}

	g.holdback = append(g.holdback, delta...)
	sig := g.detector.Feed(delta)

	threshold := g.cfg.TextThreshold
	if block == BlockThinking {
		threshold = g.cfg.ThinkingThreshold
	}

	if g.cfg.Mode == ModeObserve {
		if sig.Fired && sig.Severity >= threshold && !g.observedCollapsed {
			g.observedCollapsed = true
		} else if g.observedCollapsed {
			g.postDetectBytes += len(delta)
		}
		emit := g.drainHoldbackOverflow()
		action := "flush"
		if sig.Fired && sig.Severity >= threshold {
			action = "observe"
		}
		return Directive{
			Emit:             emit,
			Action:           action,
			Signal:           sig,
			PostDetectionTok: estimateTokens(g.postDetectBytes),
		}
	}

	if sig.Fired && sig.Severity >= threshold {
		// Determine cut boundary relative to holdback.
		var cutLimit int
		if sig.LoopStartOffset >= g.emittedOffset {
			// Common case: loop-start sits inside the holdback.
			rel := int(sig.LoopStartOffset - g.emittedOffset)
			if rel > len(g.holdback) {
				rel = len(g.holdback)
			}
			cutLimit = LastSentenceBoundary(g.holdback, rel)
		} else {
			// Older-than-holdback case: keep up to last sentence boundary still in holdback.
			cutLimit = LastSentenceBoundary(g.holdback, len(g.holdback))
		}

		var emit []byte
		if cutLimit > 0 {
			emit = append([]byte(nil), g.holdback[:cutLimit]...)
		}
		droppedBytes := len(g.holdback) - cutLimit
		g.emittedOffset += int64(len(emit))
		g.holdback = g.holdback[:0]

		// Try bounded resample if enabled and within K / extra-token / remaining-budget bounds.
		if g.cfg.Mode == ModeResample && g.cfg.ResampleEnabled &&
			g.resampleAttempts < g.cfg.ResampleMaxRetries &&
			g.remainingMaxTokens > 0 &&
			(g.cfg.ResampleExtraCap == 0 || g.resampleTokensSpent < g.cfg.ResampleExtraCap) {
			g.resampleAttempts++
			budget := g.remainingMaxTokens
			if g.cfg.ResampleExtraCap > 0 {
				remCap := g.cfg.ResampleExtraCap - g.resampleTokensSpent
				if remCap < budget {
					budget = remCap
				}
			}
			if budget > 0 {
				g.resampleTokensSpent += budget
				g.remainingMaxTokens -= budget
				nextTemp := g.requestedTemp + g.cfg.ResampleTempStep*float64(g.resampleAttempts)
				if nextTemp > g.cfg.ResampleMaxTemp {
					nextTemp = g.cfg.ResampleMaxTemp
				}
				stopSeq := sig.LoopSpan
				if len(stopSeq) > 128 {
					stopSeq = stopSeq[:128]
				}
				// Reset detector window for the resampled continuation.
				g.detector.window = g.detector.window[:0]
				return Directive{
					Emit:               emit,
					Action:             "resample",
					Stop:               false,
					Signal:             sig,
					DroppedHoldbackTok: estimateTokens(droppedBytes),
					Resample: &ResampleRequest{
						Temperature:       nextTemp,
						RepetitionPenalty: g.cfg.ResampleRepPenalty,
						MinP:              g.cfg.ResampleMinP,
						StopSequence:      stopSeq,
						MaxTokens:         budget,
						Attempt:           g.resampleAttempts,
					},
				}
			}
		}

		// Fall through to deterministic truncate.
		g.stopped = true
		mapping := PinnedStopReason(block, g.visibleTextStarted)
		return Directive{
			Emit:               emit,
			Action:             "truncate",
			Stop:               true,
			StopReason:         &mapping,
			Signal:             sig,
			DroppedHoldbackTok: estimateTokens(droppedBytes),
		}
	}

	emit := g.drainHoldbackOverflow()
	return Directive{Emit: emit, Action: "flush", Signal: sig}
}

func (g *CollapseGuardrail) drainHoldbackOverflow() []byte {
	if len(g.holdback) <= g.cfg.HoldbackBytes {
		return nil
	}
	flushN := len(g.holdback) - g.cfg.HoldbackBytes
	emit := append([]byte(nil), g.holdback[:flushN]...)
	copy(g.holdback, g.holdback[flushN:])
	g.holdback = g.holdback[:len(g.holdback)-flushN]
	g.emittedOffset += int64(flushN)
	return emit
}

// Finish flushes any held-back bytes at normal end-of-stream.
func (g *CollapseGuardrail) Finish() []byte {
	if g.stopped || len(g.holdback) == 0 {
		return nil
	}
	emit := append([]byte(nil), g.holdback...)
	g.emittedOffset += int64(len(emit))
	g.holdback = g.holdback[:0]
	return emit
}

// FailOpenFlush guarantees the fail-open contract: on any bus/module/detector
// error, flush all held-back bytes unchanged so the turn never fails.
func (g *CollapseGuardrail) FailOpenFlush() []byte {
	g.stopped = false
	emit := append([]byte(nil), g.holdback...)
	g.emittedOffset += int64(len(emit))
	g.holdback = g.holdback[:0]
	return emit
}
