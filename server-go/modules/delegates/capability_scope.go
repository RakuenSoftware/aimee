package delegates

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"sort"
	"strings"
	"time"
)

// CapabilityScopeState distinguishes unbound, explicitly empty, and bounded tool lists.
type CapabilityScopeState string

const (
	ScopeUnbound    CapabilityScopeState = "unbound"
	ScopeBoundEmpty CapabilityScopeState = "bound_empty"
	ScopeBoundList  CapabilityScopeState = "bound_list"
)

// CapabilityGrant describes one resolved permission and its enforcement point.
type CapabilityGrant struct {
	Permission       string `json:"permission"`
	Scope            string `json:"scope"`
	EnforcementPoint string `json:"enforcement_point"` // mount | api | tool_surface
	Enforced         bool   `json:"enforced"`
}

// CapabilityResolveInput captures the complete resolve-once inputs for a delegate invocation.
type CapabilityResolveInput struct {
	PrincipalID     string
	WorkspaceID     string
	InvocationID    string
	ProviderID      string
	CatalogRevision string
	AdapterRevision string
	RoleName        string
	RoleTools       []string // explicit role definition replaces built-ins
	OverrideTools   []string // may only narrow RoleTools
	DeniedTools     []string
	Grants          []CapabilityGrant
	ProviderMap     map[string]string // canonical -> provider wire name (injective)
	ExpiresAt       time.Time
}

// EffectiveCapabilitySet is the immutable, digest-bound tool and permission
// ceiling resolved once before provider construction and shared identically by
// disclosure and dispatch.
type EffectiveCapabilitySet struct {
	State           CapabilityScopeState
	PrincipalID     string
	WorkspaceID     string
	InvocationID    string
	ProviderID      string
	CatalogRevision string
	AdapterRevision string
	SetDigest       string
	ExpiresAt       time.Time

	canonicalAllowed map[string]struct{}
	canonicalOrder   []string
	canonToProvider  map[string]string
	providerToCanon  map[string]string
	grants           []CapabilityGrant
}

var (
	ErrCapabilityInvalidInput     = errors.New("delegates: invalid or incomplete capability resolve input")
	ErrCapabilityUnenforcedGrant  = errors.New("delegates: unenforced permission grant rejected fail-closed")
	ErrCapabilityDuplicateGrant   = errors.New("delegates: duplicate permission grant")
	ErrCapabilityAmbiguousMapping = errors.New("delegates: non-injective provider tool mapping")
	ErrCapabilityDenied           = errors.New("delegates: capability scope denied dispatch")
	ErrCapabilityScopeMismatch    = errors.New("delegates: capability scope binding mismatch")
	ErrCapabilityExpired          = errors.New("delegates: capability scope expired")
)

// ResolveEffectiveCapabilitySet resolves a delegate invocation's capability
// ceiling once and freezes the canonical set, grants, injective provider
// mapping, and SHA-256 digest. Post-bind mutations to caller inputs cannot
// affect the returned set.
func ResolveEffectiveCapabilitySet(in CapabilityResolveInput) (*EffectiveCapabilitySet, error) {
	if strings.TrimSpace(in.PrincipalID) == "" ||
		strings.TrimSpace(in.WorkspaceID) == "" ||
		strings.TrimSpace(in.InvocationID) == "" ||
		strings.TrimSpace(in.ProviderID) == "" ||
		strings.TrimSpace(in.CatalogRevision) == "" ||
		strings.TrimSpace(in.AdapterRevision) == "" ||
		strings.TrimSpace(in.RoleName) == "" {
		return nil, ErrCapabilityInvalidInput
	}

	seenGrant := make(map[string]struct{}, len(in.Grants))
	grants := make([]CapabilityGrant, 0, len(in.Grants))
	for _, g := range in.Grants {
		if strings.TrimSpace(g.Permission) == "" || strings.TrimSpace(g.Scope) == "" || strings.TrimSpace(g.EnforcementPoint) == "" {
			return nil, ErrCapabilityInvalidInput
		}
		if !g.Enforced {
			return nil, fmt.Errorf("%w: %s", ErrCapabilityUnenforcedGrant, g.Permission)
		}
		gk := g.Permission + "|" + g.Scope
		if _, dup := seenGrant[gk]; dup {
			return nil, fmt.Errorf("%w: %s", ErrCapabilityDuplicateGrant, gk)
		}
		seenGrant[gk] = struct{}{}
		grants = append(grants, g)
	}
	sort.Slice(grants, func(i, j int) bool {
		if grants[i].Permission != grants[j].Permission {
			return grants[i].Permission < grants[j].Permission
		}
		return grants[i].Scope < grants[j].Scope
	})

	denied := make(map[string]struct{}, len(in.DeniedTools))
	for _, d := range in.DeniedTools {
		if n := strings.TrimSpace(d); n != "" {
			denied[n] = struct{}{}
		}
	}

	roleSet := make(map[string]struct{}, len(in.RoleTools))
	for _, rt := range in.RoleTools {
		if n := strings.TrimSpace(rt); n != "" {
			roleSet[n] = struct{}{}
		}
	}

	// OverrideTools may only NARROW roleSet (intersect); never widen.
	candidates := in.RoleTools
	if len(in.OverrideTools) > 0 {
		narrowed := make([]string, 0, len(in.OverrideTools))
		for _, ov := range in.OverrideTools {
			n := strings.TrimSpace(ov)
			if _, inRole := roleSet[n]; inRole {
				narrowed = append(narrowed, n)
			}
		}
		candidates = narrowed
	}

	allowed := make(map[string]struct{})
	order := make([]string, 0, len(candidates))
	canonToProv := make(map[string]string)
	provToCanon := make(map[string]string)

	for _, raw := range candidates {
		c := strings.TrimSpace(raw)
		if c == "" {
			continue
		}
		if _, isDenied := denied[c]; isDenied {
			continue
		}
		if _, already := allowed[c]; already {
			continue
		}
		// Apply injective provider mapping; omissions only narrow.
		provName := c
		if in.ProviderMap != nil {
			mapped, ok := in.ProviderMap[c]
			if !ok || strings.TrimSpace(mapped) == "" {
				continue // unsupported by provider -> omitted from both disclosure & dispatch
			}
			provName = strings.TrimSpace(mapped)
		}
		if prevCanon, collision := provToCanon[provName]; collision && prevCanon != c {
			return nil, fmt.Errorf("%w: provider name %q maps to both %q and %q",
				ErrCapabilityAmbiguousMapping, provName, prevCanon, c)
		}
		allowed[c] = struct{}{}
		order = append(order, c)
		canonToProv[c] = provName
		provToCanon[provName] = c
	}

	state := ScopeBoundList
	if len(order) == 0 {
		state = ScopeBoundEmpty
	}

	digestPayload, _ := json.Marshal(struct {
		State           CapabilityScopeState `json:"state"`
		PrincipalID     string               `json:"principal_id"`
		WorkspaceID     string               `json:"workspace_id"`
		InvocationID    string               `json:"invocation_id"`
		ProviderID      string               `json:"provider_id"`
		CatalogRevision string               `json:"catalog_revision"`
		AdapterRevision string               `json:"adapter_revision"`
		Tools           []string             `json:"tools"`
		Grants          []CapabilityGrant    `json:"grants"`
	}{
		State:           state,
		PrincipalID:     in.PrincipalID,
		WorkspaceID:     in.WorkspaceID,
		InvocationID:    in.InvocationID,
		ProviderID:      in.ProviderID,
		CatalogRevision: in.CatalogRevision,
		AdapterRevision: in.AdapterRevision,
		Tools:           order,
		Grants:          grants,
	})
	sum := sha256.Sum256(digestPayload)

	return &EffectiveCapabilitySet{
		State:            state,
		PrincipalID:      in.PrincipalID,
		WorkspaceID:      in.WorkspaceID,
		InvocationID:     in.InvocationID,
		ProviderID:       in.ProviderID,
		CatalogRevision:  in.CatalogRevision,
		AdapterRevision:  in.AdapterRevision,
		SetDigest:        hex.EncodeToString(sum[:]),
		ExpiresAt:        in.ExpiresAt,
		canonicalAllowed: allowed,
		canonicalOrder:   order,
		canonToProvider:  canonToProv,
		providerToCanon:  provToCanon,
		grants:           grants,
	}, nil
}

// DiscloseProviderTools projects a provider's candidate tool list through the
// immutable capability set, preserving survivor order without duplicates.
func (s *EffectiveCapabilitySet) DiscloseProviderTools(providerCandidates []string) []string {
	if s == nil || s.State != ScopeBoundList {
		return nil
	}
	seen := make(map[string]struct{}, len(providerCandidates))
	out := make([]string, 0, len(providerCandidates))
	for _, pname := range providerCandidates {
		if _, dup := seen[pname]; dup {
			continue
		}
		if _, ok := s.providerToCanon[pname]; ok {
			seen[pname] = struct{}{}
			out = append(out, pname)
		}
	}
	return out
}

// DispatchContext carries the runtime binding checked at dispatch time.
type DispatchContext struct {
	PrincipalID     string
	WorkspaceID     string
	InvocationID    string
	ProviderID      string
	CatalogRevision string
	AdapterRevision string
	ExpectedDigest  string
	Now             time.Time
}

// AuthorizeDispatch verifies binding identity, expiry, digest, and exact
// reverse-mapped canonical membership, then invokes the execution-policy
// authorizer (when provided) for the concrete action/target.
func (s *EffectiveCapabilitySet) AuthorizeDispatch(
	ctx DispatchContext,
	providerToolName string,
	execPolicyCheck func(canonicalTool string) error,
) (string, error) {
	if s == nil || s.State == ScopeUnbound {
		return "", fmt.Errorf("%w: unbound scope", ErrCapabilityDenied)
	}
	if !s.ExpiresAt.IsZero() && !ctx.Now.IsZero() && ctx.Now.After(s.ExpiresAt) {
		return "", ErrCapabilityExpired
	}
	if ctx.PrincipalID != s.PrincipalID ||
		ctx.WorkspaceID != s.WorkspaceID ||
		ctx.InvocationID != s.InvocationID ||
		ctx.ProviderID != s.ProviderID ||
		ctx.CatalogRevision != s.CatalogRevision ||
		ctx.AdapterRevision != s.AdapterRevision ||
		ctx.ExpectedDigest != s.SetDigest {
		return "", ErrCapabilityScopeMismatch
	}
	if s.State == ScopeBoundEmpty {
		return "", fmt.Errorf("%w: bound_empty discloses and permits zero tools", ErrCapabilityDenied)
	}
	canon, ok := s.providerToCanon[providerToolName]
	if !ok {
		return "", fmt.Errorf("%w: tool %q not in immutable capability set", ErrCapabilityDenied, providerToolName)
	}
	if _, member := s.canonicalAllowed[canon]; !member {
		return "", fmt.Errorf("%w: canonical %q not allowed", ErrCapabilityDenied, canon)
	}
	if execPolicyCheck != nil {
		if err := execPolicyCheck(canon); err != nil {
			return "", fmt.Errorf("%w: execution-policy denied %s: %v", ErrCapabilityDenied, canon, err)
		}
	}
	return canon, nil
}
