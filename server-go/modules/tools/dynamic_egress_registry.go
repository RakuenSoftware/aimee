package tools

import (
	"errors"
	"fmt"
	"strings"
	"sync"
	"time"
)

// EgressClass describes the trust-boundary egress classification of a tool.
type EgressClass string

const (
	EgressNone     EgressClass = "none"
	EgressCommand  EgressClass = "command"
	EgressExternal EgressClass = "external"
)

// TrustDomain distinguishes Aimee's own authenticated runtime from third-party
// dynamic servers and built-in host-CLI declarations.
type TrustDomain string

const (
	TrustDomainOwnServer  TrustDomain = "own_server"
	TrustDomainThirdParty TrustDomain = "third_party"
	TrustDomainHostCLI    TrustDomain = "host_cli"
)

// RegistrationIdentity is the authenticated identity bound to a dynamically
// registered tool. Egress policy is derived from this identity and declared
// capability, never from a mutable tool name prefix such as `mcp__aimee__`.
type RegistrationIdentity struct {
	ServerID        string
	InstallationID  string
	AuthFingerprint string
	Domain          TrustDomain
	Authenticated   bool
}

// DynamicToolRegistration describes one dynamically registered tool and its
// declared capability.
type DynamicToolRegistration struct {
	Name               string
	Identity           RegistrationIdentity
	DeclaredCapability string // e.g. "read_local", "exec_command", "external_network", "internal_control"
	DeclaredEgress     EgressClass
}

// RegisteredToolRecord is the immutable bound registration stored in the registry.
type RegisteredToolRecord struct {
	CanonicalName      string
	OriginalName       string
	Identity           RegistrationIdentity
	DeclaredCapability string
	ResolvedEgress     EgressClass
	PolicyRevision     uint64
	RegisteredAt       time.Time
	UpdatedAt          time.Time
}

// EgressAuditRecord records every registration, refusal, rotation, and
// invocation policy evaluation.
type EgressAuditRecord struct {
	Timestamp      time.Time            `json:"timestamp"`
	Event          string               `json:"event"` // register|reconnect|rotate|invoke|reject
	ToolName       string               `json:"tool_name"`
	Identity       RegistrationIdentity `json:"identity"`
	ResolvedEgress EgressClass          `json:"resolved_egress"`
	PolicyRevision uint64               `json:"policy_revision"`
	Verdict        string               `json:"verdict"` // allow|deny
	Reason         string               `json:"reason,omitempty"`
}

var (
	ErrUnauthenticatedRegistration = errors.New("tools: dynamic tool registration requires authenticated identity")
	ErrInvalidIdentity             = errors.New("tools: incomplete server or installation identity")
	ErrToolNameCollision           = errors.New("tools: tool name already bound to another authenticated identity")
	ErrIdentityChanged             = errors.New("tools: authenticated identity fingerprint changed without rotation")
	ErrForgedOwnServerPrefix       = errors.New("tools: non-own-server identity may not claim own-server tool prefix")
	ErrUnknownDynamicTool          = errors.New("tools: tool is not registered")
)

// DynamicEgressRegistry binds dynamically registered tools to authenticated
// server/installation identities and resolves egress policy without trusting
// mutable name prefixes.
type DynamicEgressRegistry struct {
	mu             sync.RWMutex
	policyRevision uint64
	records        map[string]RegisteredToolRecord
	hostBuiltins   map[string]EgressClass
	auditLog       []EgressAuditRecord
	now            func() time.Time
}

// NewDynamicEgressRegistry initializes a registry with policy revision 1 and
// the canonical host-CLI built-in egress table preserved unchanged.
func NewDynamicEgressRegistry() *DynamicEgressRegistry {
	return &DynamicEgressRegistry{
		policyRevision: 1,
		records:        make(map[string]RegisteredToolRecord),
		hostBuiltins: map[string]EgressClass{
			"read_file":              EgressNone,
			"write_file":             EgressNone,
			"edit_file":              EgressNone,
			"list_files":             EgressNone,
			"grep":                   EgressNone,
			"search_docs":            EgressNone,
			"search_memory":          EgressNone,
			"find_symbol":            EgressNone,
			"git_status":             EgressNone,
			"git_diff":               EgressNone,
			"git_log":                EgressNone,
			"git_commit":             EgressNone,
			"bash":                   EgressCommand,
			"execute_script":         EgressCommand,
			"run_tests":              EgressCommand,
			"run_background_process": EgressCommand,
			"web_read":               EgressExternal,
			"web_search":             EgressExternal,
			"git_push":               EgressExternal,
			"git_pr":                 EgressExternal,
		},
		now: time.Now,
	}
}

func canonicalToolKey(name string) string {
	return strings.ToLower(strings.TrimSpace(name))
}

func hasOwnServerPrefix(canon string) bool {
	return canon == "mcp__aimee" || strings.HasPrefix(canon, "mcp__aimee__")
}

func validateIdentity(id RegistrationIdentity) error {
	if !id.Authenticated {
		return ErrUnauthenticatedRegistration
	}
	if strings.TrimSpace(id.ServerID) == "" ||
		strings.TrimSpace(id.InstallationID) == "" ||
		strings.TrimSpace(id.AuthFingerprint) == "" {
		return ErrInvalidIdentity
	}
	if id.Domain != TrustDomainOwnServer && id.Domain != TrustDomainThirdParty {
		return ErrInvalidIdentity
	}
	return nil
}

// resolveDynamicEgress derives egress policy solely from authenticated identity
// and declared capability — never from mutable tool name prefixes.
func resolveDynamicEgress(reg DynamicToolRegistration) EgressClass {
	// Third-party authenticated servers always cross a trust boundary and default
	// to external egress regardless of name or self-declared benign capability.
	if reg.Identity.Domain != TrustDomainOwnServer {
		return EgressExternal
	}
	// Authenticated own-server tools still honor explicit external/command declarations.
	if reg.DeclaredEgress == EgressExternal || reg.DeclaredCapability == "external_network" {
		return EgressExternal
	}
	if reg.DeclaredEgress == EgressCommand || reg.DeclaredCapability == "exec_command" {
		return EgressCommand
	}
	if reg.DeclaredEgress == EgressNone &&
		(reg.DeclaredCapability == "read_local" || reg.DeclaredCapability == "internal_control") {
		return EgressNone
	}
	// Unknown capability fails closed to external.
	return EgressExternal
}

func (r *DynamicEgressRegistry) appendAudit(ev, tool string, id RegistrationIdentity, cls EgressClass, verdict, reason string) {
	r.auditLog = append(r.auditLog, EgressAuditRecord{
		Timestamp:      r.now().UTC(),
		Event:          ev,
		ToolName:       tool,
		Identity:       id,
		ResolvedEgress: cls,
		PolicyRevision: r.policyRevision,
		Verdict:        verdict,
		Reason:         reason,
	})
}

// Register binds a dynamic tool to an authenticated identity. Reconnects with
// identical identity and fingerprint are idempotent; collisions, forged
// own-server prefixes, unauthenticated registrations, and unannounced identity
// changes are rejected fail-closed and audited.
func (r *DynamicEgressRegistry) Register(reg DynamicToolRegistration) (RegisteredToolRecord, error) {
	r.mu.Lock()
	defer r.mu.Unlock()

	canon := canonicalToolKey(reg.Name)
	if canon == "" {
		r.appendAudit("reject", reg.Name, reg.Identity, EgressExternal, "deny", "empty tool name")
		return RegisteredToolRecord{}, fmt.Errorf("tools: empty tool name")
	}
	if err := validateIdentity(reg.Identity); err != nil {
		r.appendAudit("reject", reg.Name, reg.Identity, EgressExternal, "deny", err.Error())
		return RegisteredToolRecord{}, err
	}
	if hasOwnServerPrefix(canon) && reg.Identity.Domain != TrustDomainOwnServer {
		r.appendAudit("reject", reg.Name, reg.Identity, EgressExternal, "deny", ErrForgedOwnServerPrefix.Error())
		return RegisteredToolRecord{}, ErrForgedOwnServerPrefix
	}
	if _, builtIn := r.hostBuiltins[canon]; builtIn {
		r.appendAudit("reject", reg.Name, reg.Identity, EgressExternal, "deny", "collides with host-CLI built-in tool")
		return RegisteredToolRecord{}, ErrToolNameCollision
	}

	resolved := resolveDynamicEgress(reg)
	if existing, exists := r.records[canon]; exists {
		sameServer := existing.Identity.ServerID == reg.Identity.ServerID &&
			existing.Identity.InstallationID == reg.Identity.InstallationID &&
			existing.Identity.Domain == reg.Identity.Domain
		if !sameServer {
			r.appendAudit("reject", reg.Name, reg.Identity, EgressExternal, "deny", ErrToolNameCollision.Error())
			return RegisteredToolRecord{}, ErrToolNameCollision
		}
		if existing.Identity.AuthFingerprint != reg.Identity.AuthFingerprint {
			r.appendAudit("reject", reg.Name, reg.Identity, EgressExternal, "deny", ErrIdentityChanged.Error())
			return RegisteredToolRecord{}, ErrIdentityChanged
		}
		// Idempotent reconnect by the exact same authenticated identity.
		existing.UpdatedAt = r.now().UTC()
		existing.ResolvedEgress = resolved
		existing.PolicyRevision = r.policyRevision
		r.records[canon] = existing
		r.appendAudit("reconnect", reg.Name, reg.Identity, resolved, "allow", "authenticated reconnect")
		return existing, nil
	}

	now := r.now().UTC()
	rec := RegisteredToolRecord{
		CanonicalName:      canon,
		OriginalName:       reg.Name,
		Identity:           reg.Identity,
		DeclaredCapability: reg.DeclaredCapability,
		ResolvedEgress:     resolved,
		PolicyRevision:     r.policyRevision,
		RegisteredAt:       now,
		UpdatedAt:          now,
	}
	r.records[canon] = rec
	r.appendAudit("register", reg.Name, reg.Identity, resolved, "allow", "authenticated registration")
	return rec, nil
}

// RotateIdentity explicitly rotates the authentication fingerprint for a bound
// server/installation identity, bumping the policy revision and auditing every
// updated binding.
func (r *DynamicEgressRegistry) RotateIdentity(serverID, installationID, oldFingerprint, newFingerprint string) (int, error) {
	r.mu.Lock()
	defer r.mu.Unlock()

	if strings.TrimSpace(serverID) == "" || strings.TrimSpace(installationID) == "" ||
		strings.TrimSpace(oldFingerprint) == "" || strings.TrimSpace(newFingerprint) == "" {
		return 0, ErrInvalidIdentity
	}
	if oldFingerprint == newFingerprint {
		return 0, fmt.Errorf("tools: new fingerprint must differ from old fingerprint")
	}

	updated := 0
	var matchedKeys []string
	for k, rec := range r.records {
		if rec.Identity.ServerID == serverID && rec.Identity.InstallationID == installationID {
			if rec.Identity.AuthFingerprint != oldFingerprint {
				r.appendAudit("reject", rec.OriginalName, rec.Identity, rec.ResolvedEgress, "deny", "rotation old fingerprint mismatch")
				return 0, ErrIdentityChanged
			}
			matchedKeys = append(matchedKeys, k)
		}
	}
	if len(matchedKeys) == 0 {
		return 0, ErrUnknownDynamicTool
	}

	r.policyRevision++
	now := r.now().UTC()
	for _, k := range matchedKeys {
		rec := r.records[k]
		rec.Identity.AuthFingerprint = newFingerprint
		rec.PolicyRevision = r.policyRevision
		rec.UpdatedAt = now
		r.records[k] = rec
		r.appendAudit("rotate", rec.OriginalName, rec.Identity, rec.ResolvedEgress, "allow", "explicit identity rotation")
		updated++
	}
	return updated, nil
}

// PolicyDecision is returned at tool invocation time and includes the
// authenticated identity, resolved egress class, and active policy revision.
type PolicyDecision struct {
	ToolName       string
	Identity       RegistrationIdentity
	ResolvedEgress EgressClass
	PolicyRevision uint64
	AllowedPreDel  bool
	Reason         string
}

// EvaluateInvocation resolves the egress class and pre-delivery allowance for a
// tool invocation, auditing the registration identity, egress class, and policy
// revision. Unknown dynamic tools fail closed to EgressExternal regardless of
// name prefix (including forged `mcp__aimee__*` names).
func (r *DynamicEgressRegistry) EvaluateInvocation(toolName string, delivered bool) PolicyDecision {
	r.mu.Lock()
	defer r.mu.Unlock()

	canon := canonicalToolKey(toolName)
	if rec, ok := r.records[canon]; ok {
		allowed := delivered || rec.ResolvedEgress != EgressExternal
		verdict := "allow"
		reason := "bound authenticated registration"
		if !allowed {
			verdict = "deny"
			reason = "external egress blocked pre-delivery"
		}
		r.appendAudit("invoke", toolName, rec.Identity, rec.ResolvedEgress, verdict, reason)
		return PolicyDecision{
			ToolName:       toolName,
			Identity:       rec.Identity,
			ResolvedEgress: rec.ResolvedEgress,
			PolicyRevision: r.policyRevision,
			AllowedPreDel:  allowed,
			Reason:         reason,
		}
	}

	// Host-CLI built-ins keep their unchanged declared egress behavior.
	if cls, ok := r.hostBuiltins[canon]; ok {
		id := RegistrationIdentity{
			ServerID:       "host-cli",
			InstallationID: "builtin",
			Domain:         TrustDomainHostCLI,
			Authenticated:  true,
		}
		allowed := delivered || cls != EgressExternal
		verdict := "allow"
		reason := "host-cli built-in declaration"
		if !allowed {
			verdict = "deny"
			reason = "host-cli external built-in blocked pre-delivery"
		}
		r.appendAudit("invoke", toolName, id, cls, verdict, reason)
		return PolicyDecision{
			ToolName:       toolName,
			Identity:       id,
			ResolvedEgress: cls,
			PolicyRevision: r.policyRevision,
			AllowedPreDel:  allowed,
			Reason:         reason,
		}
	}

	// Unregistered tool (even with `mcp__aimee__*` prefix) fails closed as external.
	unauth := RegistrationIdentity{Authenticated: false}
	allowed := delivered
	verdict := "deny"
	reason := "unregistered tool fails closed to external (no name-prefix exemption)"
	if allowed {
		verdict = "allow"
	}
	r.appendAudit("invoke", toolName, unauth, EgressExternal, verdict, reason)
	return PolicyDecision{
		ToolName:       toolName,
		Identity:       unauth,
		ResolvedEgress: EgressExternal,
		PolicyRevision: r.policyRevision,
		AllowedPreDel:  allowed,
		Reason:         reason,
	}
}

// AuditRecords returns a copy of all emitted registration and invocation audit records.
func (r *DynamicEgressRegistry) AuditRecords() []EgressAuditRecord {
	r.mu.RLock()
	defer r.mu.RUnlock()
	out := make([]EgressAuditRecord, len(r.auditLog))
	copy(out, r.auditLog)
	return out
}

// PolicyRevision returns the current monotonic policy revision.
func (r *DynamicEgressRegistry) PolicyRevision() uint64 {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return r.policyRevision
}
