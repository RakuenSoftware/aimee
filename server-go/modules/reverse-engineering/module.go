// Package reverseengineering implements the optional reverse-engineering Go
// module for Aimee. It runs as an isolated bus-attached process under
// installModuleNetworkGuard() and exposes bounded, read-only static artifact,
// binary, archive, model-artifact, evidence-ledger, and optional external
// disassembler capabilities through Aimee's unified command registry.
package reverseengineering

import (
	"context"
	"encoding/json"
	"fmt"
	"os"
	"strings"
	"time"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	// PrincipalRef is the permanent bus identity declared in
	// tests/baselines/modules/canonical-inventory.yaml.
	PrincipalRef uint32 = 36

	// StageCommand handles JSON command invocations over the shared command wire.
	StageCommand uint32 = 1

	// EventCommand is 4096 + PrincipalRef*256 + StageCommand.
	EventCommand uint32 = 4096 + PrincipalRef*256 + StageCommand

	// EventDescribeCommands is 4096 + PrincipalRef*256 + ring.StageDescribeCommands.
	EventDescribeCommands uint32 = 4096 + PrincipalRef*256 + ring.StageDescribeCommands

	SurfaceCLI uint32 = 1 << 0
	SurfaceRPC uint32 = 1 << 1
	SurfaceMCP uint32 = 1 << 2
	SurfaceACP uint32 = 1 << 3

	MCPDiscoverable uint32 = 1
)

var declaredCommands = []ring.CommandDefinition{
	{Group: "re", Verb: "inspect", Summary: "Triage any local artifact: SHA-256, format detection, leading bytes, and ranked next probes.", Surfaces: SurfaceCLI | SurfaceRPC | SurfaceMCP | SurfaceACP, Visibility: MCPDiscoverable},
	{Group: "re", Verb: "binary", Summary: "Inspect ELF, PE, Mach-O, or Fat executable headers, sections, segments, symbols, and DWARF units.", Surfaces: SurfaceCLI | SurfaceRPC | SurfaceMCP | SurfaceACP, Visibility: MCPDiscoverable},
	{Group: "re", Verb: "hardening", Summary: "Inspect binary mitigation posture (PIE, NX, RELRO, canary, CFG) with explicit unknown states.", Surfaces: SurfaceCLI | SurfaceRPC | SurfaceMCP | SurfaceACP, Visibility: MCPDiscoverable},
	{Group: "re", Verb: "imports", Summary: "List paginated dynamic/static imports and linked libraries from an executable.", Surfaces: SurfaceCLI | SurfaceRPC | SurfaceMCP | SurfaceACP, Visibility: MCPDiscoverable},
	{Group: "re", Verb: "exports", Summary: "List paginated exported symbols from an executable.", Surfaces: SurfaceCLI | SurfaceRPC | SurfaceMCP | SurfaceACP, Visibility: MCPDiscoverable},
	{Group: "re", Verb: "strings", Summary: "Extract bounded ASCII and UTF-16LE strings with file offsets and optional regex filter.", Surfaces: SurfaceCLI | SurfaceRPC | SurfaceMCP | SurfaceACP, Visibility: MCPDiscoverable},
	{Group: "re", Verb: "go_binary", Summary: "Extract embedded Go compiler version, module graph, replacements, and build settings.", Surfaces: SurfaceCLI | SurfaceRPC | SurfaceMCP | SurfaceACP, Visibility: MCPDiscoverable},
	{Group: "re", Verb: "archive", Summary: "Inspect ZIP, JAR, APK, VSIX, ASAR, and tar(.gz) archives with zip-bomb admission guards.", Surfaces: SurfaceCLI | SurfaceRPC | SurfaceMCP | SurfaceACP, Visibility: MCPDiscoverable},
	{Group: "re", Verb: "model_artifact", Summary: "Inspect GGUF, safetensors, and PyTorch/pickle headers and opcodes statically (never unpickles).", Surfaces: SurfaceCLI | SurfaceRPC | SurfaceMCP | SurfaceACP, Visibility: MCPDiscoverable},
	{Group: "re", Verb: "compare", Summary: "Compare two retained Evidence records with coverage-aware added/removed sets.", Surfaces: SurfaceCLI | SurfaceRPC | SurfaceMCP | SurfaceACP, Visibility: MCPDiscoverable},
	{Group: "re", Verb: "evidence", Summary: "List, page, export, or reset retained inspection Evidence records.", Surfaces: SurfaceCLI | SurfaceRPC | SurfaceMCP | SurfaceACP, Visibility: MCPDiscoverable},
	{Group: "re", Verb: "unknowns", Summary: "Track open and resolved investigation Unknowns linked to Evidence IDs.", Surfaces: SurfaceCLI | SurfaceRPC | SurfaceMCP | SurfaceACP, Visibility: MCPDiscoverable},
	{Group: "re", Verb: "settings", Summary: "Inspect or atomically update runtime analysis admission and delivery budgets.", Surfaces: SurfaceCLI | SurfaceRPC | SurfaceMCP | SurfaceACP, Visibility: MCPDiscoverable},
	{Group: "re", Verb: "disassemble", Summary: "Run read-only static disassembly through a configured external backend (objdump or rizin).", Surfaces: SurfaceCLI | SurfaceRPC | SurfaceMCP | SurfaceACP, Visibility: MCPDiscoverable},
}

// DeclaredCommands returns the canonical command set owned by this module.
func DeclaredCommands() []ring.CommandDefinition {
	out := make([]ring.CommandDefinition, len(declaredCommands))
	copy(out, declaredCommands)
	return out
}

// Module owns the reverse-engineering runtime state: settings, Evidence ledger,
// and an optional read-only external disassembler backend.
type Module struct {
	settings *Settings
	ledger   *EvidenceLedger
	backend  ExternalBackend
}

// Option customizes a Module during construction or tests.
type Option func(*Module)

func WithLedgerMaxBytes(maxBytes int64) Option {
	return func(m *Module) {
		m.ledger = NewEvidenceLedger(maxBytes)
	}
}

func WithBackend(backend ExternalBackend) Option {
	return func(m *Module) {
		m.backend = backend
	}
}

func NewModule(opts ...Option) *Module {
	m := &Module{
		settings: NewSettingsFromEnv(),
		ledger:   NewEvidenceLedger(defaultLedgerMaxBytes),
		backend:  NewBackendFromEnv(),
	}
	for _, opt := range opts {
		if opt != nil {
			opt(m)
		}
	}
	return m
}

func NewHandler(opts ...Option) ring.ModuleHandler {
	return NewModule(opts...).Handle
}

// Handle dispatches bus stages for reverse-engineering.
func (m *Module) Handle(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	switch invocation.StageID {
	case ring.StageDescribeCommands:
		if invocation.Cancelled() {
			return nil, ring.ModuleStatusCancelled
		}
		reply, err := ring.EncodeCommandDeclaration(request, StageCommand, declaredCommands)
		if err != nil {
			return nil, ring.ModuleStatusInvalidRequest
		}
		return reply, ring.ModuleStatusOK

	case StageCommand:
		verb, args, _, err := ring.DecodeCommandWithContext(request)
		if err != nil {
			return nil, ring.ModuleStatusInvalidRequest
		}
		if invocation.Cancelled() {
			return encodeResult(cancelledError("re." + verb).MarshalEnvelope())
		}
		body := m.dispatchCommand(invocation, verb, args)
		return encodeResult(body)

	default:
		return nil, ring.ModuleStatusInvalidRequest
	}
}

func encodeResult(body json.RawMessage) ([]byte, ring.ModuleStatus) {
	frame, err := ring.EncodeCommandResult(body)
	if err != nil {
		return nil, ring.ModuleStatusInternal
	}
	return frame, ring.ModuleStatusOK
}

func (m *Module) dispatchCommand(invocation ring.ModuleInvocation, verb string, rawArgs json.RawMessage) json.RawMessage {
	switch verb {
	case "inspect":
		return m.cmdInspect(rawArgs)
	case "binary":
		return m.cmdBinary(rawArgs)
	case "hardening":
		return m.cmdHardening(rawArgs)
	case "imports":
		return m.cmdImportsExports(rawArgs, false)
	case "exports":
		return m.cmdImportsExports(rawArgs, true)
	case "strings":
		return m.cmdStrings(rawArgs)
	case "go_binary":
		return m.cmdGoBinary(rawArgs)
	case "archive":
		return m.cmdArchive(rawArgs)
	case "model_artifact":
		return m.cmdModelArtifact(rawArgs)
	case "compare":
		return m.cmdCompare(rawArgs)
	case "evidence":
		return m.cmdEvidence(rawArgs)
	case "unknowns":
		return m.cmdUnknowns(rawArgs)
	case "settings":
		return m.cmdSettings(rawArgs)
	case "disassemble":
		return m.cmdDisassemble(invocation, rawArgs)
	default:
		var names []string
		for _, c := range declaredCommands {
			names = append(names, c.Verb)
		}
		return lookupMissError(
			"re."+verb,
			"unknown_verb",
			fmt.Sprintf("unknown reverse-engineering verb %q", verb),
			"Choose one of the declared verbs in candidates.",
			names,
		).MarshalEnvelope()
	}
}

func decodeArgs(op string, raw json.RawMessage, dst any) *ErrorDetail {
	if len(raw) == 0 {
		raw = json.RawMessage(`{}`)
	}
	if err := json.Unmarshal(raw, dst); err != nil {
		return invalidRequestError(op, "", fmt.Sprintf("malformed JSON arguments: %v", err),
			"Pass a valid JSON object matching the command's parameter contract.")
	}
	return nil
}

func (m *Module) cmdInspect(raw json.RawMessage) json.RawMessage {
	var req struct {
		Path            string `json:"path"`
		ContentBase64   string `json:"content_base64,omitempty"`
		ContentEncoding string `json:"content_encoding,omitempty"`
		MaxFileBytes    *int64 `json:"max_file_bytes,omitempty"`
		Detail          string `json:"detail,omitempty"`
	}
	if err := decodeArgs("re.inspect", raw, &req); err != nil {
		return err.MarshalEnvelope()
	}
	art, err := m.readBoundedArtifact("re.inspect", req.Path, req.ContentBase64, req.ContentEncoding, req.MaxFileBytes)
	if err != nil {
		return err.MarshalEnvelope()
	}
	det := detectArtifactFormats(art.Bytes, art.Path)
	ev := &Evidence{
		Operation:      "re.inspect",
		ProvenanceTier: "tier3_untrusted",
		Target:         TargetIdentity{Path: art.Path, SizeBytes: art.Size, SHA256: art.SHA256, Format: det.PrimaryFormat},
		Coverage:       CoverageComplete,
		Summary: map[string]any{
			"primary_format": det.PrimaryFormat,
			"candidates":     det.Candidates,
			"size_bytes":     art.Size,
			"sha256":         art.SHA256,
			"next_probes":    det.NextProbes,
		},
		Observed: map[string]any{
			"leading_hex":    art.LeadingHex,
			"primary_format": det.PrimaryFormat,
			"candidates":     det.Candidates,
			"next_probes":    det.NextProbes,
		},
		Limitations: det.Notes,
	}
	out, derr := m.deliverEvidence(ev, req.Detail)
	if derr != nil {
		return derr.MarshalEnvelope()
	}
	return out
}

func (m *Module) cmdBinary(raw json.RawMessage) json.RawMessage {
	var req struct {
		Path            string `json:"path"`
		ContentBase64   string `json:"content_base64,omitempty"`
		ContentEncoding string `json:"content_encoding,omitempty"`
		Offset          int    `json:"offset,omitempty"`
		Limit           int    `json:"limit,omitempty"`
		MaxFileBytes    *int64 `json:"max_file_bytes,omitempty"`
		MaxEntries      *int64 `json:"max_entries,omitempty"`
		Detail          string `json:"detail,omitempty"`
	}
	if err := decodeArgs("re.binary", raw, &req); err != nil {
		return err.MarshalEnvelope()
	}
	maxEntries, _, _, err := m.settings.ResolveInt64("re.binary", "max_entries", SettingMaxEntries, req.MaxEntries)
	if err != nil {
		return err.MarshalEnvelope()
	}
	art, err := m.readBoundedArtifact("re.binary", req.Path, req.ContentBase64, req.ContentEncoding, req.MaxFileBytes)
	if err != nil {
		return err.MarshalEnvelope()
	}
	ev, err := inspectBinary("re.binary", art, req.Offset, req.Limit, maxEntries)
	if err != nil {
		return err.MarshalEnvelope()
	}
	out, derr := m.deliverEvidence(ev, req.Detail)
	if derr != nil {
		return derr.MarshalEnvelope()
	}
	return out
}

func (m *Module) cmdHardening(raw json.RawMessage) json.RawMessage {
	var req struct {
		Path            string `json:"path"`
		ContentBase64   string `json:"content_base64,omitempty"`
		ContentEncoding string `json:"content_encoding,omitempty"`
		MaxFileBytes    *int64 `json:"max_file_bytes,omitempty"`
		Detail          string `json:"detail,omitempty"`
	}
	if err := decodeArgs("re.hardening", raw, &req); err != nil {
		return err.MarshalEnvelope()
	}
	art, err := m.readBoundedArtifact("re.hardening", req.Path, req.ContentBase64, req.ContentEncoding, req.MaxFileBytes)
	if err != nil {
		return err.MarshalEnvelope()
	}
	ev, err := inspectHardening("re.hardening", art)
	if err != nil {
		return err.MarshalEnvelope()
	}
	out, derr := m.deliverEvidence(ev, req.Detail)
	if derr != nil {
		return derr.MarshalEnvelope()
	}
	return out
}

func (m *Module) cmdImportsExports(raw json.RawMessage, exports bool) json.RawMessage {
	op := "re.imports"
	if exports {
		op = "re.exports"
	}
	var req struct {
		Path            string `json:"path"`
		ContentBase64   string `json:"content_base64,omitempty"`
		ContentEncoding string `json:"content_encoding,omitempty"`
		Offset          int    `json:"offset,omitempty"`
		Limit           int    `json:"limit,omitempty"`
		MaxFileBytes    *int64 `json:"max_file_bytes,omitempty"`
		Detail          string `json:"detail,omitempty"`
	}
	if err := decodeArgs(op, raw, &req); err != nil {
		return err.MarshalEnvelope()
	}
	art, err := m.readBoundedArtifact(op, req.Path, req.ContentBase64, req.ContentEncoding, req.MaxFileBytes)
	if err != nil {
		return err.MarshalEnvelope()
	}
	ev, err := inspectImportsOrExports(op, art, exports, req.Offset, req.Limit)
	if err != nil {
		return err.MarshalEnvelope()
	}
	out, derr := m.deliverEvidence(ev, req.Detail)
	if derr != nil {
		return derr.MarshalEnvelope()
	}
	return out
}

func (m *Module) cmdStrings(raw json.RawMessage) json.RawMessage {
	var req struct {
		Path            string `json:"path"`
		ContentBase64   string `json:"content_base64,omitempty"`
		ContentEncoding string `json:"content_encoding,omitempty"`
		MinLen          int    `json:"min_len,omitempty"`
		Offset          int    `json:"offset,omitempty"`
		Limit           int    `json:"limit,omitempty"`
		Pattern         string `json:"pattern,omitempty"`
		MaxFileBytes    *int64 `json:"max_file_bytes,omitempty"`
		MaxStrings      *int64 `json:"max_strings,omitempty"`
		Detail          string `json:"detail,omitempty"`
	}
	if err := decodeArgs("re.strings", raw, &req); err != nil {
		return err.MarshalEnvelope()
	}
	maxStrings, _, _, err := m.settings.ResolveInt64("re.strings", "max_strings", SettingMaxStrings, req.MaxStrings)
	if err != nil {
		return err.MarshalEnvelope()
	}
	art, err := m.readBoundedArtifact("re.strings", req.Path, req.ContentBase64, req.ContentEncoding, req.MaxFileBytes)
	if err != nil {
		return err.MarshalEnvelope()
	}
	ev, err := extractStrings("re.strings", art, req.MinLen, req.Offset, req.Limit, maxStrings, req.Pattern)
	if err != nil {
		return err.MarshalEnvelope()
	}
	out, derr := m.deliverEvidence(ev, req.Detail)
	if derr != nil {
		return derr.MarshalEnvelope()
	}
	return out
}

func (m *Module) cmdGoBinary(raw json.RawMessage) json.RawMessage {
	var req struct {
		Path            string `json:"path"`
		ContentBase64   string `json:"content_base64,omitempty"`
		ContentEncoding string `json:"content_encoding,omitempty"`
		MaxFileBytes    *int64 `json:"max_file_bytes,omitempty"`
		Detail          string `json:"detail,omitempty"`
	}
	if err := decodeArgs("re.go_binary", raw, &req); err != nil {
		return err.MarshalEnvelope()
	}
	art, err := m.readBoundedArtifact("re.go_binary", req.Path, req.ContentBase64, req.ContentEncoding, req.MaxFileBytes)
	if err != nil {
		return err.MarshalEnvelope()
	}
	ev, err := inspectGoBinary("re.go_binary", art)
	if err != nil {
		return err.MarshalEnvelope()
	}
	out, derr := m.deliverEvidence(ev, req.Detail)
	if derr != nil {
		return derr.MarshalEnvelope()
	}
	return out
}

func (m *Module) cmdArchive(raw json.RawMessage) json.RawMessage {
	var req struct {
		Path              string `json:"path"`
		ContentBase64     string `json:"content_base64,omitempty"`
		ContentEncoding   string `json:"content_encoding,omitempty"`
		Member            string `json:"member,omitempty"`
		Offset            int    `json:"offset,omitempty"`
		Limit             int    `json:"limit,omitempty"`
		MaxFileBytes      *int64 `json:"max_file_bytes,omitempty"`
		MaxArchiveEntries *int64 `json:"max_archive_entries,omitempty"`
		MaxInflateBytes   *int64 `json:"max_inflate_bytes,omitempty"`
		MaxInflateRatio   *int64 `json:"max_inflate_ratio,omitempty"`
		Detail            string `json:"detail,omitempty"`
	}
	if err := decodeArgs("re.archive", raw, &req); err != nil {
		return err.MarshalEnvelope()
	}
	art, err := m.readBoundedArtifact("re.archive", req.Path, req.ContentBase64, req.ContentEncoding, req.MaxFileBytes)
	if err != nil {
		return err.MarshalEnvelope()
	}
	ev, err := m.inspectArchive("re.archive", art, req.Member, req.Offset, req.Limit, req.MaxArchiveEntries, req.MaxInflateBytes, req.MaxInflateRatio)
	if err != nil {
		return err.MarshalEnvelope()
	}
	out, derr := m.deliverEvidence(ev, req.Detail)
	if derr != nil {
		return derr.MarshalEnvelope()
	}
	return out
}

func (m *Module) cmdModelArtifact(raw json.RawMessage) json.RawMessage {
	var req struct {
		Path            string `json:"path"`
		ContentBase64   string `json:"content_base64,omitempty"`
		ContentEncoding string `json:"content_encoding,omitempty"`
		MaxFileBytes    *int64 `json:"max_file_bytes,omitempty"`
		Detail          string `json:"detail,omitempty"`
	}
	if err := decodeArgs("re.model_artifact", raw, &req); err != nil {
		return err.MarshalEnvelope()
	}
	art, err := m.readBoundedArtifact("re.model_artifact", req.Path, req.ContentBase64, req.ContentEncoding, req.MaxFileBytes)
	if err != nil {
		return err.MarshalEnvelope()
	}
	ev, err := inspectModelArtifact("re.model_artifact", art)
	if err != nil {
		return err.MarshalEnvelope()
	}
	out, derr := m.deliverEvidence(ev, req.Detail)
	if derr != nil {
		return derr.MarshalEnvelope()
	}
	return out
}

func (m *Module) cmdCompare(raw json.RawMessage) json.RawMessage {
	var req struct {
		BeforeEvidenceID string `json:"before_evidence_id"`
		AfterEvidenceID  string `json:"after_evidence_id"`
		Field            string `json:"field,omitempty"`
	}
	if err := decodeArgs("re.compare", raw, &req); err != nil {
		return err.MarshalEnvelope()
	}
	if req.BeforeEvidenceID == "" || req.AfterEvidenceID == "" {
		return invalidRequestError("re.compare", "before_evidence_id",
			"both before_evidence_id and after_evidence_id are required",
			"List retained evidence IDs with re.evidence (action=list) and pass both IDs.").MarshalEnvelope()
	}
	before, okB := m.ledger.Get(req.BeforeEvidenceID)
	after, okA := m.ledger.Get(req.AfterEvidenceID)
	if !okB || !okA {
		missing := req.BeforeEvidenceID
		if okB {
			missing = req.AfterEvidenceID
		}
		return lookupMissError("re.compare", "evidence_not_found",
			fmt.Sprintf("retained evidence %q not found in session ledger", missing),
			"Call re.evidence with action=list to inspect available evidence IDs.", nil).MarshalEnvelope()
	}
	if before.Operation != after.Operation {
		return invalidRequestError("re.compare", "after_evidence_id",
			fmt.Sprintf("cannot compare evidence from different operations (%s vs %s)", before.Operation, after.Operation),
			"Pass two retained Evidence records produced by the same inspection operation.").MarshalEnvelope()
	}

	field := req.Field
	if field == "" {
		switch before.Operation {
		case "re.imports":
			field = "imports"
		case "re.exports":
			field = "exports"
		case "re.archive":
			field = "entries"
		case "re.binary":
			field = "symbols"
		case "re.strings":
			field = "strings"
		default:
			field = "libraries"
		}
	}

	extractNames := func(ev *Evidence, key string) ([]string, bool) {
		val, exists := ev.Observed[key]
		if !exists {
			return nil, false
		}
		rawBytes, _ := json.Marshal(val)
		var strList []string
		if json.Unmarshal(rawBytes, &strList) == nil {
			return strList, true
		}
		var objList []map[string]any
		if json.Unmarshal(rawBytes, &objList) == nil {
			out := make([]string, 0, len(objList))
			for _, item := range objList {
				for _, cand := range []string{"name", "path", "value"} {
					if s, ok := item[cand].(string); ok && s != "" {
						out = append(out, s)
						break
					}
				}
			}
			return out, true
		}
		return nil, false
	}

	left, okL := extractNames(before, field)
	right, okR := extractNames(after, field)
	if !okL || !okR {
		return lookupMissError("re.compare", "field_not_comparable",
			fmt.Sprintf("field %q is not present as a comparable collection on both records", field),
			"Select an observed collection field such as imports, exports, symbols, entries, strings, or libraries.", nil).MarshalEnvelope()
	}

	added, removed, common := compareStringSets(left, right)
	compCov := CoverageComplete
	var limitations []string
	if before.Coverage != CoverageComplete || after.Coverage != CoverageComplete {
		compCov = CoveragePartial
		limitations = append(limitations, fmt.Sprintf("source coverage is (%s, %s); absence in either slice does not establish absence in unexamined items", before.Coverage, after.Coverage))
	}

	resp := map[string]any{
		"status": "ok",
		"comparison": map[string]any{
			"before_evidence_id": before.EvidenceID,
			"after_evidence_id":  after.EvidenceID,
			"before_sha256":      before.Target.SHA256,
			"after_sha256":       after.Target.SHA256,
			"identical_bytes":    before.Target.SHA256 == after.Target.SHA256,
			"field":              field,
			"coverage":           compCov,
			"common_count":       common,
			"added":              added,
			"removed":            removed,
			"limitations":        limitations,
		},
	}
	out, _ := json.Marshal(resp)
	return out
}

func (m *Module) cmdEvidence(raw json.RawMessage) json.RawMessage {
	var req struct {
		Action     string `json:"action"` // "list" | "get" | "page" | "export" | "reset"
		EvidenceID string `json:"evidence_id,omitempty"`
		Field      string `json:"field,omitempty"`
		Offset     int    `json:"offset,omitempty"`
		Limit      int    `json:"limit,omitempty"`
	}
	if err := decodeArgs("re.evidence", raw, &req); err != nil {
		return err.MarshalEnvelope()
	}
	if req.Action == "" {
		req.Action = "list"
	}
	switch req.Action {
	case "list":
		resp := map[string]any{
			"status":  "ok",
			"stats":   m.ledger.Stats(),
			"records": m.ledger.List(),
		}
		out, _ := json.Marshal(resp)
		return out
	case "get", "export":
		ev, ok := m.ledger.Get(req.EvidenceID)
		if !ok {
			return lookupMissError("re.evidence", "evidence_not_found",
				fmt.Sprintf("evidence_id %q is not in the session ledger", req.EvidenceID),
				"Run re.evidence with action=list to see retained evidence IDs.", nil).MarshalEnvelope()
		}
		resp := map[string]any{"status": "ok", "evidence": ev}
		out, _ := json.Marshal(resp)
		return out
	case "page":
		ev, ok := m.ledger.Get(req.EvidenceID)
		if !ok {
			return lookupMissError("re.evidence", "evidence_not_found",
				fmt.Sprintf("evidence_id %q is not in the session ledger", req.EvidenceID),
				"Run re.evidence with action=list to see retained evidence IDs.", nil).MarshalEnvelope()
		}
		if req.Field != "" {
			val, exists := ev.Observed[req.Field]
			if !exists {
				keys := make([]string, 0, len(ev.Observed))
				for k := range ev.Observed {
					keys = append(keys, k)
				}
				return lookupMissError("re.evidence", "field_not_found",
					fmt.Sprintf("field %q not found in observed evidence", req.Field),
					"Select one of the observed fields in candidates.", keys).MarshalEnvelope()
			}
			rawVal, _ := json.Marshal(val)
			var slice []any
			if json.Unmarshal(rawVal, &slice) == nil {
				page, truncated := paginateSlice(slice, req.Offset, req.Limit)
				resp := map[string]any{
					"status":      "ok",
					"evidence_id": ev.EvidenceID,
					"field":       req.Field,
					"offset":      req.Offset,
					"limit":       req.Limit,
					"total":       len(slice),
					"truncated":   truncated,
					"items":       page,
				}
				out, _ := json.Marshal(resp)
				return out
			}
			resp := map[string]any{"status": "ok", "evidence_id": ev.EvidenceID, "field": req.Field, "value": val}
			out, _ := json.Marshal(resp)
			return out
		}
		full, _ := json.Marshal(ev)
		chunk := req.Limit
		if chunk <= 0 {
			chunk = 16384
		}
		start := req.Offset
		if start < 0 {
			start = 0
		}
		if start > len(full) {
			start = len(full)
		}
		end := start + chunk
		if end > len(full) {
			end = len(full)
		}
		resp := map[string]any{
			"status":      "ok",
			"evidence_id": ev.EvidenceID,
			"offset":      start,
			"total_bytes": len(full),
			"truncated":   end < len(full),
			"chunk":       string(full[start:end]),
		}
		out, _ := json.Marshal(resp)
		return out
	case "reset":
		cleared := m.ledger.Reset()
		resp := map[string]any{"status": "ok", "cleared_records": cleared, "stats": m.ledger.Stats()}
		out, _ := json.Marshal(resp)
		return out
	default:
		return invalidRequestError("re.evidence", "action",
			fmt.Sprintf("unsupported action %q", req.Action),
			"Use action list, get, page, export, or reset.").MarshalEnvelope()
	}
}

func (m *Module) cmdUnknowns(raw json.RawMessage) json.RawMessage {
	var req struct {
		Action      string   `json:"action"` // "list" | "add" | "resolve"
		UnknownID   string   `json:"unknown_id,omitempty"`
		Question    string   `json:"question,omitempty"`
		Resolution  string   `json:"resolution,omitempty"`
		Status      string   `json:"status,omitempty"`
		EvidenceIDs []string `json:"evidence_ids,omitempty"`
	}
	if err := decodeArgs("re.unknowns", raw, &req); err != nil {
		return err.MarshalEnvelope()
	}
	if req.Action == "" {
		req.Action = "list"
	}
	switch req.Action {
	case "list":
		resp := map[string]any{"status": "ok", "unknowns": m.ledger.ListUnknowns(req.Status)}
		out, _ := json.Marshal(resp)
		return out
	case "add":
		if strings.TrimSpace(req.Question) == "" {
			return invalidRequestError("re.unknowns", "question", "question is required for action=add",
				"State the open investigation question clearly.").MarshalEnvelope()
		}
		entry := m.ledger.AddUnknown(req.Question, req.EvidenceIDs)
		resp := map[string]any{"status": "ok", "unknown": entry}
		out, _ := json.Marshal(resp)
		return out
	case "resolve":
		if req.UnknownID == "" || strings.TrimSpace(req.Resolution) == "" {
			return invalidRequestError("re.unknowns", "unknown_id", "unknown_id and resolution are required for action=resolve",
				"Provide the unknown_id from re.unknowns (action=list) and a non-empty resolution.").MarshalEnvelope()
		}
		entry, ok := m.ledger.ResolveUnknown(req.UnknownID, req.Resolution, req.EvidenceIDs)
		if !ok {
			return lookupMissError("re.unknowns", "unknown_not_found",
				fmt.Sprintf("unknown %q not found", req.UnknownID),
				"Run re.unknowns with action=list to find valid unknown_id values.", nil).MarshalEnvelope()
		}
		resp := map[string]any{"status": "ok", "unknown": entry}
		out, _ := json.Marshal(resp)
		return out
	default:
		return invalidRequestError("re.unknowns", "action", fmt.Sprintf("unsupported action %q", req.Action),
			"Use action list, add, or resolve.").MarshalEnvelope()
	}
}

func (m *Module) cmdSettings(raw json.RawMessage) json.RawMessage {
	var req struct {
		Action           string          `json:"action"` // "inspect" | "update"
		ExpectedRevision *uint64         `json:"expected_revision,omitempty"`
		Changes          []SettingChange `json:"changes,omitempty"`
	}
	if err := decodeArgs("re.settings", raw, &req); err != nil {
		return err.MarshalEnvelope()
	}
	if req.Action == "" {
		req.Action = "inspect"
	}
	switch req.Action {
	case "inspect":
		rev, list := m.settings.Snapshot()
		resp := map[string]any{"status": "ok", "revision": rev, "settings": list}
		out, _ := json.Marshal(resp)
		return out
	case "update":
		rev, changed, err := m.settings.Apply(req.ExpectedRevision, req.Changes)
		if err != nil {
			return err.MarshalEnvelope()
		}
		_, list := m.settings.Snapshot()
		resp := map[string]any{"status": "ok", "revision": rev, "changed": changed, "settings": list}
		out, _ := json.Marshal(resp)
		return out
	default:
		return invalidRequestError("re.settings", "action", fmt.Sprintf("unsupported action %q", req.Action),
			"Use action inspect or update.").MarshalEnvelope()
	}
}

func (m *Module) cmdDisassemble(invocation ring.ModuleInvocation, raw json.RawMessage) json.RawMessage {
	var req struct {
		Path            string `json:"path"`
		ContentBase64   string `json:"content_base64,omitempty"`
		ContentEncoding string `json:"content_encoding,omitempty"`
		Symbol          string `json:"symbol,omitempty"`
		Section         string `json:"section,omitempty"`
		Arch            string `json:"arch,omitempty"`
		Bits            int    `json:"bits,omitempty"`
		BaseAddr        string `json:"base_addr,omitempty"`
		FileOffset      int64  `json:"file_offset,omitempty"`
		Length          int64  `json:"length,omitempty"`
		MaxInstructions int    `json:"max_instructions,omitempty"`
		Mode            string `json:"mode,omitempty"`
		TimeoutMS       *int64 `json:"timeout_ms,omitempty"`
		MaxOutput       *int64 `json:"max_output_bytes,omitempty"`
		Detail          string `json:"detail,omitempty"`
	}
	if err := decodeArgs("re.disassemble", raw, &req); err != nil {
		return err.MarshalEnvelope()
	}
	if req.Mode != "" && req.Mode != "disassemble" {
		return policyDeniedError(
			"re.disassemble",
			"dynamic_or_mutating_mode_denied",
			fmt.Sprintf("mode %q is not permitted; reverse-engineering module enforces read-only static mode", req.Mode),
			"Use static mode (disassemble) or omit mode.",
		).MarshalEnvelope()
	}
	if req.FileOffset < 0 || req.Length < 0 {
		return invalidRequestError(
			"re.disassemble",
			"file_offset",
			"file_offset and length must be non-negative",
			"Pass file_offset >= 0 and length >= 0.",
		).MarshalEnvelope()
	}
	art, err := m.readBoundedArtifact("re.disassemble", req.Path, req.ContentBase64, req.ContentEncoding, nil)
	if err != nil {
		return err.MarshalEnvelope()
	}
	if req.FileOffset > int64(len(art.Bytes)) {
		return invalidRequestError(
			"re.disassemble",
			"file_offset",
			fmt.Sprintf("file_offset %d exceeds artifact size %d", req.FileOffset, len(art.Bytes)),
			"Pass a file_offset within the artifact bounds.",
		).MarshalEnvelope()
	}
	if m.backend == nil {
		return prerequisiteUnavailableError(
			"re.disassemble",
			"backend_unconfigured",
			"no external read-only disassembler backend is configured",
			"Ask the user whether to configure a local read-only disassembler (AIMEE_RE_BACKEND_BIN=objdump|rizin). Built-in static inspection (re.inspect, re.binary, re.hardening, re.imports, re.exports, re.strings, re.go_binary, re.archive, re.model_artifact) works without an external backend.",
		).MarshalEnvelope()
	}
	timeoutMS, _, _, err := m.settings.ResolveInt64("re.disassemble", "timeout_ms", SettingBackendTimeoutMS, req.TimeoutMS)
	if err != nil {
		return err.MarshalEnvelope()
	}
	maxOut, _, _, err := m.settings.ResolveInt64("re.disassemble", "max_output_bytes", SettingMaxBackendOutput, req.MaxOutput)
	if err != nil {
		return err.MarshalEnvelope()
	}

	ctx := context.Background()
	if invocation.Cancelled() {
		return cancelledError("re.disassemble").MarshalEnvelope()
	}
	backendPath := art.Path
	sliced := req.FileOffset > 0 || req.Length > 0
	if strings.TrimSpace(req.ContentBase64) != "" || sliced {
		stageBytes := art.Bytes
		if sliced {
			end := int64(len(art.Bytes))
			if req.Length > 0 && req.FileOffset+req.Length < end {
				end = req.FileOffset + req.Length
			}
			stageBytes = art.Bytes[req.FileOffset:end]
		}
		tmp, terr := os.CreateTemp("", "aimee-re-disasm-*")
		if terr != nil {
			return targetUnavailableError(
				"re.disassemble",
				fmt.Sprintf("cannot stage artifact for disassembler: %v", terr),
				"Verify temporary directory permissions and retry.",
			).MarshalEnvelope()
		}
		tmpPath := tmp.Name()
		defer os.Remove(tmpPath)
		if _, werr := tmp.Write(stageBytes); werr != nil {
			tmp.Close()
			return targetUnavailableError(
				"re.disassemble",
				fmt.Sprintf("cannot write staged artifact: %v", werr),
				"Verify temporary directory space and retry.",
			).MarshalEnvelope()
		}
		tmp.Close()
		backendPath = tmpPath
	}
	res, berr := m.backend.Run(ctx, DisassembleRequest{
		Path:            backendPath,
		Symbol:          req.Symbol,
		Section:         req.Section,
		Arch:            req.Arch,
		Bits:            req.Bits,
		BaseAddr:        req.BaseAddr,
		MaxInstructions: req.MaxInstructions,
		Mode:            "disassemble",
		Timeout:         time.Duration(timeoutMS) * time.Millisecond,
		MaxOutput:       maxOut,
	})
	if berr != nil {
		return berr.MarshalEnvelope()
	}
	cov := CoverageComplete
	var limitations []string
	if res.Truncated {
		cov = CoveragePartial
		limitations = append(limitations, fmt.Sprintf("disassembly output reached max_output_bytes=%d", maxOut))
	}
	ev := &Evidence{
		Operation:      "re.disassemble",
		ProvenanceTier: "tier3_untrusted",
		Target:         TargetIdentity{Path: art.Path, SizeBytes: art.Size, SHA256: art.SHA256, Format: detectArtifactFormats(art.Bytes, art.Path).PrimaryFormat},
		Coverage:       cov,
		Summary: map[string]any{
			"engine":    res.Engine,
			"symbol":    req.Symbol,
			"section":   req.Section,
			"bytes":     len(res.Output),
			"truncated": res.Truncated,
		},
		Observed: map[string]any{
			"engine":      res.Engine,
			"symbol":      req.Symbol,
			"section":     req.Section,
			"disassembly": res.Output,
			"truncated":   res.Truncated,
		},
		Limitations: limitations,
	}
	out, derr := m.deliverEvidence(ev, req.Detail)
	if derr != nil {
		return derr.MarshalEnvelope()
	}
	return out
}
