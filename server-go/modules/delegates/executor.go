package delegates

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"time"

	delegatecontract "github.com/RakuenSoftware/aimee/server-go/delegate"
	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/busclient"
)

var errNoConfiguredAgents = errors.New("agent registry has no agents")

type Executor interface {
	Execute(context.Context, delegatecontract.Invocation) delegatecontract.InvocationResult
}

// compatibleBool preserves the roster format accepted by the C routing side.
// Current writers emit JSON booleans, while pre-migration agents.json files may
// contain 0/1. Reject every other shape so malformed operator configuration
// still fails loudly instead of silently enabling an agent.
type compatibleBool bool

func (b *compatibleBool) UnmarshalJSON(data []byte) error {
	switch string(bytes.TrimSpace(data)) {
	case "true", "1":
		*b = true
		return nil
	case "false", "0":
		*b = false
		return nil
	default:
		return fmt.Errorf("expected boolean or legacy 0/1, got %s", data)
	}
}

type routingCompetenceEntry struct {
	Role     string         `json:"role"`
	Score    float64        `json:"score"`
	Minimum  float64        `json:"minimum"`
	Eligible compatibleBool `json:"eligible"`
	Reason   string         `json:"reason"`
}

// routingCompetence accepts both the canonical per-role assessment array written
// by the providers module (e.g. [] or [{"role":"code","score":85,"minimum":70,"eligible":true}])
// and a legacy/shorthand scalar integer score.
type routingCompetence struct {
	Scalar  int
	Entries []routingCompetenceEntry
}

func (c *routingCompetence) UnmarshalJSON(data []byte) error {
	trimmed := bytes.TrimSpace(data)
	if len(trimmed) == 0 || bytes.Equal(trimmed, []byte("null")) {
		*c = routingCompetence{}
		return nil
	}
	if trimmed[0] == '[' {
		var entries []routingCompetenceEntry
		if err := json.Unmarshal(trimmed, &entries); err != nil {
			return fmt.Errorf("expected routing_competence array or integer: %w", err)
		}
		*c = routingCompetence{Entries: entries}
		return nil
	}
	var scalar int
	if err := json.Unmarshal(trimmed, &scalar); err != nil {
		return fmt.Errorf("expected routing_competence array or integer, got %s", trimmed)
	}
	*c = routingCompetence{Scalar: scalar}
	return nil
}

func (c routingCompetence) MarshalJSON() ([]byte, error) {
	if c.Entries != nil {
		return json.Marshal(c.Entries)
	}
	if c.Scalar != 0 {
		return json.Marshal(c.Scalar)
	}
	return []byte("[]"), nil
}

func (c routingCompetence) scoreForRole(role string) int {
	if len(c.Entries) > 0 {
		for _, e := range c.Entries {
			if e.Role == role {
				return int(e.Score)
			}
		}
		return 0
	}
	return c.Scalar
}

func (c routingCompetence) meetsRole(role string) bool {
	for _, e := range c.Entries {
		if e.Role == role {
			return bool(e.Eligible)
		}
	}
	return true
}

type agentEntry struct {
	Name              string            `json:"name"`
	Model             string            `json:"model"`
	Backend           string            `json:"backend"`
	Provider          string            `json:"provider"`
	CLIKind           string            `json:"cli_kind"`
	CLICmd            string            `json:"cli_cmd"`
	Enabled           *compatibleBool   `json:"enabled"`
	PrimaryOnly       bool              `json:"primary_only"`
	Roles             []string          `json:"roles"`
	Personas          []string          `json:"personas"`
	MaxParallel       *int              `json:"max_parallel"`
	Available         *compatibleBool   `json:"delegate_available"`
	CostTier          *int              `json:"cost_tier"`
	PriceInPerMtok    float64           `json:"price_in_per_mtok"`
	PriceOutPerMtok   float64           `json:"price_out_per_mtok"`
	RoutingCompetence routingCompetence `json:"routing_competence"`
	MaxScope          string            `json:"max_scope"`
	Local             bool              `json:"local"`
	Endpoint          string            `json:"endpoint"`
	BaseURL           string            `json:"base_url"`
	APIKeyEnv         string            `json:"api_key_env"`
	AuthMode          string            `json:"auth_mode"`
}

type agentRegistry struct {
	DefaultAgent string       `json:"default_agent"`
	Agents       []agentEntry `json:"agents"`
	// The same roster under its current key. `aimee model local` writes
	// models.json with the entries under "models"; the older agents.json put
	// them under "agents". This executor prefers models.json, so reading only
	// "agents" meant the file it chose first was the one it could not read:
	// registering a model the documented way left every delegation refused with
	// "agent registry has no agents", and delegation only worked on a machine
	// old enough to still have an agents.json.
	Models []agentEntry `json:"models"`
}

// roster is the entry list under whichever key this file uses. Both spellings
// carry the same entry shape, so the reader does not care which it got.
func (r agentRegistry) roster() []agentEntry {
	if len(r.Agents) > 0 {
		return r.Agents
	}
	return r.Models
}

// RegistryExecutor selects the current configured registration. Native providers
// execute through the canonical, C host owner. Unstructured and
// unknown CLI commands are never internal model candidates or execution fallbacks.
type RegistryExecutor struct {
	host          delegatecontract.StageCaller
	httpTransport HTTPTransport
	home          string
	path          string
	fileInfo      os.FileInfo
	digest        [sha256.Size]byte
	mu            sync.RWMutex
	registry      agentRegistry
	stamp         int64
	limitMu       sync.Mutex
	limits        map[string]*agentLimiter
}

type agentLimiter struct {
	mu      sync.Mutex
	max     int
	inUse   int
	changed chan struct{}
}

// SetHTTPTransport configures the egress-backed HTTP transport for non-CLI cheap delegates.
func (r *RegistryExecutor) SetHTTPTransport(transport HTTPTransport) {
	r.mu.Lock()
	r.httpTransport = transport
	r.mu.Unlock()
}

func isLocalAgent(a agentEntry) bool {
	if a.Local {
		return true
	}
	b := strings.ToLower(strings.TrimSpace(a.Backend))
	p := strings.ToLower(strings.TrimSpace(a.Provider))
	return b == "ollama" || b == "local" || b == "llama.cpp" || p == "ollama" || p == "local"
}

func agentHasCostMetadata(a agentEntry) bool {
	return a.CostTier != nil || a.PriceInPerMtok > 0 || a.PriceOutPerMtok > 0 || a.Local || isLocalAgent(a)
}

func agentEstimatedCostScore(a agentEntry) float64 {
	if isLocalAgent(a) {
		return 0
	}
	if a.PriceInPerMtok > 0 || a.PriceOutPerMtok > 0 {
		return a.PriceInPerMtok*0.75 + a.PriceOutPerMtok*0.25
	}
	if a.CostTier != nil {
		return float64(*a.CostTier) * 10.0
	}
	return 1e9
}

func agentScopeAdmits(a agentEntry, scope string) bool {
	if strings.TrimSpace(scope) != "whole_task" {
		return true
	}
	ms := strings.ToLower(strings.TrimSpace(a.MaxScope))
	return ms == "" || ms == "whole_task"
}

func agentRunnable(a agentEntry, allowHTTP bool) bool {
	if strings.TrimSpace(a.CLICmd) != "" {
		return canonicalModelAdapter(a)
	}
	return allowHTTP && agentSupportsHTTP(a)
}

func agentPreferCheaper(a, b agentEntry, role, defaultName string, premium bool) bool {
	scoreA := a.RoutingCompetence.scoreForRole(role)
	scoreB := b.RoutingCompetence.scoreForRole(role)
	if premium {
		if scoreA != scoreB {
			return scoreA > scoreB
		}
	}
	ca, cb := agentEstimatedCostScore(a), agentEstimatedCostScore(b)
	if ca != cb {
		return ca < cb
	}
	la, lb := isLocalAgent(a), isLocalAgent(b)
	if la != lb {
		return la
	}
	da := defaultName != "" && (a.Name == defaultName || a.Model == defaultName)
	db := defaultName != "" && (b.Name == defaultName || b.Model == defaultName)
	if da != db {
		return !da
	}
	if scoreA != scoreB {
		return scoreA > scoreB
	}
	return a.Name < b.Name
}

func NewRegistryExecutor(home string) (*RegistryExecutor, error) {
	if home == "" {
		return nil, errors.New("AIMEE_HOME is required for delegate execution")
	}
	r := &RegistryExecutor{home: home, limits: make(map[string]*agentLimiter)}
	if _, err := r.load(); err != nil && !errors.Is(err, os.ErrNotExist) && !errors.Is(err, errNoConfiguredAgents) {
		return nil, err
	}
	return r, nil
}

func (r *RegistryExecutor) load() (agentRegistry, error) {
	// Setup may create models.json after this long-lived executor starts. Resolve
	// the authoritative owner on every load; only an absent canonical entry may
	// select the legacy file. A broken symlink is an error, not legacy authority.
	// File I/O and SHA-256 hashing run outside r.mu so concurrent delegate
	// dispatches do not serialize on disk reads.
	path := filepath.Join(r.home, "models.json")
	file, err := os.Open(path)
	if errors.Is(err, os.ErrNotExist) {
		if _, entryErr := os.Lstat(path); !errors.Is(entryErr, os.ErrNotExist) {
			// The canonical entry exists but is unusable; do not let constructor
			// treat its target ENOENT as an unconfigured first boot.
			return agentRegistry{}, fmt.Errorf("open canonical agent registry entry: %v", err)
		}
		path = filepath.Join(r.home, "agents.json")
		file, err = os.Open(path)
	}
	if err != nil {
		return agentRegistry{}, fmt.Errorf("open agent registry: %w", err)
	}
	defer file.Close()
	info, err := file.Stat()
	if err != nil {
		return agentRegistry{}, fmt.Errorf("stat agent registry: %w", err)
	}
	const maxAgentRegistryBytes = 16 << 20
	body, err := io.ReadAll(io.LimitReader(file, maxAgentRegistryBytes+1))
	if err != nil {
		return agentRegistry{}, fmt.Errorf("read agent registry: %w", err)
	}
	if len(body) > maxAgentRegistryBytes {
		return agentRegistry{}, fmt.Errorf("agent registry exceeds %d bytes", maxAgentRegistryBytes)
	}
	// Bind the cache to the selected owner and actual file bytes. Atomic owner
	// writes and in-place rewrites can preserve timestamps and file sizes.
	digest := sha256.Sum256(body)
	stamp := info.ModTime().UnixNano()
	r.mu.RLock()
	if r.path == path && r.fileInfo != nil && os.SameFile(r.fileInfo, info) &&
		r.stamp == stamp && r.fileInfo.Size() == info.Size() &&
		r.digest == digest && len(r.registry.roster()) > 0 {
		cached := r.registry
		r.mu.RUnlock()
		return cached, nil
	}
	r.mu.RUnlock()

	var registry agentRegistry
	if err := json.Unmarshal(body, &registry); err != nil {
		return agentRegistry{}, fmt.Errorf("decode agent registry: %w", err)
	}
	if len(registry.roster()) == 0 {
		return agentRegistry{}, errNoConfiguredAgents
	}
	for _, agent := range registry.roster() {
		if agent.MaxParallel != nil && *agent.MaxParallel < 0 {
			return agentRegistry{}, fmt.Errorf("agent %q has negative max_parallel", agent.Name)
		}
	}
	r.mu.Lock()
	r.registry, r.path, r.fileInfo, r.stamp, r.digest = registry, path, info, stamp, digest
	r.mu.Unlock()
	return registry, nil
}

func enabled(a agentEntry) bool { return a.Enabled == nil || bool(*a.Enabled) }

func available(a agentEntry) bool { return a.Available == nil || bool(*a.Available) }

var errUnsupportedModelAdapter = errors.New("unsupported delegate model adapter: use a canonical Claude or Codex host registration")

func canonicalModelAdapter(a agentEntry) bool {
	switch strings.ToLower(strings.TrimSpace(a.CLIKind)) {
	case "claude", "claude-code", "codex", "gemini":
		return true
	default:
		return false
	}
}

func containsOrWildcard(values []string, wanted string, emptyMeansAll bool) bool {
	if len(values) == 0 {
		return emptyMeansAll
	}
	for _, value := range values {
		if value == "all" || value == wanted {
			return true
		}
	}
	return false
}

func eligible(a agentEntry, role, persona string) bool {
	return a.RoutingCompetence.meetsRole(role) &&
		containsOrWildcard(a.Roles, role, false) &&
		containsOrWildcard(a.Personas, persona, true)
}

func agentMaxParallel(a agentEntry) int {
	if a.MaxParallel == nil {
		return 3 // AGENT_DEFAULT_MAX_PARALLEL
	}
	return *a.MaxParallel // zero is the configured unlimited form
}

func (r *RegistryExecutor) limiter(agent agentEntry) *agentLimiter {
	r.limitMu.Lock()
	defer r.limitMu.Unlock()
	if r.limits == nil {
		r.limits = make(map[string]*agentLimiter)
	}
	limiter := r.limits[agent.Name]
	if limiter == nil {
		limiter = &agentLimiter{changed: make(chan struct{})}
		r.limits[agent.Name] = limiter
	}
	limiter.mu.Lock()
	max := agentMaxParallel(agent)
	if limiter.max != max {
		limiter.max = max
		close(limiter.changed)
		limiter.changed = make(chan struct{})
	}
	limiter.mu.Unlock()
	return limiter
}

func (l *agentLimiter) acquire(ctx context.Context) (func(), error) {
	for {
		l.mu.Lock()
		if l.max <= 0 || l.inUse < l.max {
			l.inUse++
			l.mu.Unlock()
			var once sync.Once
			return func() {
				once.Do(func() {
					l.mu.Lock()
					l.inUse--
					close(l.changed)
					l.changed = make(chan struct{})
					l.mu.Unlock()
				})
			}, nil
		}
		changed := l.changed
		l.mu.Unlock()
		select {
		case <-ctx.Done():
			if errors.Is(ctx.Err(), context.DeadlineExceeded) {
				return nil, errors.Join(delegatecontract.ErrDelegateCapacityDeadline, ctx.Err())
			}
			return nil, ctx.Err()
		case <-changed:
		}
	}
}

func (l *agentLimiter) occupancy() int {
	l.mu.Lock()
	defer l.mu.Unlock()
	return l.inUse
}

func selectorUnbound(selector string) bool {
	return selector == "" || selector == "$random"
}

type groupCandidate struct {
	agent    agentEntry
	provider string
	model    string
	active   int
	max      int
}

func groupCandidateLess(a, b groupCandidate, providerUses, modelUses, agentUses map[string]int) bool {
	as := providerUses[a.provider] + modelUses[a.model]
	bs := providerUses[b.provider] + modelUses[b.model]
	if as != bs {
		return as < bs
	}
	if agentUses[a.agent.Name] != agentUses[b.agent.Name] {
		return agentUses[a.agent.Name] < agentUses[b.agent.Name]
	}
	if agentHasCostMetadata(a.agent) || agentHasCostMetadata(b.agent) {
		ca, cb := agentEstimatedCostScore(a.agent), agentEstimatedCostScore(b.agent)
		if ca != cb {
			return ca < cb
		}
	}
	return a.agent.Name < b.agent.Name
}

// PlanGroup chooses the complete seat assignment before any provider work is
// launched. It preserves role/persona eligibility, primary exclusion,
// provider/model diversity, current occupancy, explicit pins and per-agent
// capacity. Returned agent names are opaque participant handles to callers.
func (r *RegistryExecutor) PlanGroup(ctx context.Context,
	seats []delegatecontract.GroupPlanSeat) ([]string, error) {
	if ctx == nil {
		ctx = context.Background()
	}
	registry, err := r.load()
	if err != nil {
		return nil, err
	}
	candidates := make([]groupCandidate, 0, len(registry.roster()))
	bySelector := make(map[string]groupCandidate)
	r.mu.RLock()
	allowHTTP := r.httpTransport != nil
	r.mu.RUnlock()
	for _, agent := range registry.roster() {
		if !enabled(agent) || !available(agent) || agent.PrimaryOnly || !agentRunnable(agent, allowHTTP) {
			continue
		}
		provider, model := strings.TrimSpace(agent.Provider), strings.TrimSpace(agent.Model)
		if provider == "" {
			provider = agent.Name
		}
		if model == "" {
			model = agent.Name
		}
		candidate := groupCandidate{agent: agent, provider: provider, model: model,
			active: r.limiter(agent).occupancy(), max: agentMaxParallel(agent)}
		candidates = append(candidates, candidate)
		bySelector[agent.Name] = candidate
		if strings.TrimSpace(agent.Model) != "" {
			bySelector[agent.Model] = candidate
		}
	}
	models := make([]string, len(seats))
	providerUses, modelUses, agentUses := map[string]int{}, map[string]int{}, map[string]int{}
	assign := func(index int, candidate groupCandidate) error {
		if candidate.max > 0 && candidate.active+agentUses[candidate.agent.Name] >= candidate.max {
			return fmt.Errorf("%w: delegate group exceeds %s max_parallel=%d",
				delegatecontract.ErrDelegateCapacity, candidate.agent.Name, candidate.max)
		}
		models[index] = candidate.agent.Name
		providerUses[candidate.provider]++
		modelUses[candidate.model]++
		agentUses[candidate.agent.Name]++
		return nil
	}
	for i, seat := range seats {
		if err := ctx.Err(); err != nil {
			return nil, err
		}
		if selectorUnbound(seat.Model) {
			continue
		}
		candidate, exists := bySelector[seat.Model]
		if !exists || !eligible(candidate.agent, seat.Role, seat.Persona) {
			return nil, fmt.Errorf("delegate model %q is not eligible for %s/%s", seat.Model, seat.Role, seat.Persona)
		}
		if err := assign(i, candidate); err != nil {
			return nil, err
		}
	}
	for i, seat := range seats {
		if err := ctx.Err(); err != nil {
			return nil, err
		}
		if models[i] != "" {
			continue
		}
		best := -1
		hasEligible := false
		for j, candidate := range candidates {
			if !eligible(candidate.agent, seat.Role, seat.Persona) {
				continue
			}
			hasEligible = true
			if candidate.max > 0 && candidate.active+agentUses[candidate.agent.Name] >= candidate.max {
				continue
			}
			if best < 0 || groupCandidateLess(candidate, candidates[best],
				providerUses, modelUses, agentUses) {
				best = j
			}
		}
		if best < 0 {
			if hasEligible {
				// Eligible candidates filtered out only by occupancy are retryable load.
				return nil, fmt.Errorf("%w: delegate group cannot fill seat %d (%s/%s) within enabled capacity",
					delegatecontract.ErrDelegateCapacity, i+1, seat.Role, seat.Persona)
			}
			// No eligible healthy candidate is reachability, deliberately not capacity.
			return nil, fmt.Errorf("delegate group has no eligible healthy backend for seat %d (%s/%s)",
				i+1, seat.Role, seat.Persona)
		}
		if err := assign(i, candidates[best]); err != nil {
			return nil, err
		}
	}
	return models, nil
}

func selectAgent(registry agentRegistry, model, role, persona string) (agentEntry, error) {
	return selectAgentWithOptions(registry, model, role, persona, "", false, false)
}

func selectAgentWithOptions(registry agentRegistry, model, role, persona, scope string, premium, allowHTTP bool) (agentEntry, error) {
	name := strings.TrimSpace(model)
	explicit := name != "" && name != "$random"
	if explicit {
		for _, a := range registry.roster() {
			if enabled(a) && available(a) && !a.PrimaryOnly && eligible(a, role, persona) &&
				(a.Name == name || a.Model == name) {
				if strings.TrimSpace(a.CLICmd) != "" {
					if !canonicalModelAdapter(a) {
						return agentEntry{}, errUnsupportedModelAdapter
					}
					return a, nil
				}
				if allowHTTP && agentSupportsHTTP(a) {
					return a, nil
				}
			}
		}
		return agentEntry{}, fmt.Errorf("delegate model %q is not an enabled delegate agent", name)
	}

	var candidates []agentEntry
	hasCostMeta := false
	for _, a := range registry.roster() {
		if enabled(a) && available(a) && !a.PrimaryOnly && agentRunnable(a, allowHTTP) &&
			eligible(a, role, persona) && agentScopeAdmits(a, scope) {
			candidates = append(candidates, a)
			if agentHasCostMetadata(a) {
				hasCostMeta = true
			}
		}
	}
	if len(candidates) == 0 {
		return agentEntry{}, errors.New("no enabled canonical delegate model is configured; generic or unknown CLI adapters are unsupported")
	}

	defaultName := strings.TrimSpace(registry.DefaultAgent)
	if !hasCostMeta && !premium && defaultName != "" {
		for _, a := range candidates {
			if a.Name == defaultName || a.Model == defaultName {
				return a, nil
			}
		}
		return candidates[0], nil
	}

	best := candidates[0]
	for _, c := range candidates[1:] {
		if agentPreferCheaper(c, best, role, defaultName, premium) {
			best = c
		}
	}
	return best, nil
}

func (r *RegistryExecutor) Execute(ctx context.Context, request delegatecontract.Invocation) delegatecontract.InvocationResult {
	result := delegatecontract.InvocationResult{Version: delegatecontract.WireVersion, Status: "failed"}
	if ctx == nil {
		ctx = context.Background()
	}
	registry, err := r.load()
	if err != nil {
		result.Error = err.Error()
		return result
	}
	r.mu.RLock()
	allowHTTP := r.httpTransport != nil && !request.Tools && !RoleIsWrite(request.Role)
	r.mu.RUnlock()
	agent, err := selectAgentWithOptions(registry, request.Model, request.Role, request.Persona,
		request.Scope, request.RoutePremium, allowHTTP)
	if err != nil {
		result.Error = err.Error()
		return result
	}
	result.Agent = agent.Name
	release, err := r.limiter(agent).acquire(ctx)
	if err != nil {
		result.Error = err.Error()
		return result
	}
	defer release()
	if agentSupportsHTTP(agent) {
		return r.executeHTTP(ctx, agent, request)
	}
	if RoleIsWrite(request.Role) && strings.TrimSpace(request.Workdir) == "" {
		result.Error = "write-capable delegate requires an isolated worktree"
		return result
	}
	if request.Workdir != "" {
		if !filepath.IsAbs(request.Workdir) {
			result.Error = "delegate workdir must be absolute"
			return result
		}
		if _, err := os.Lstat(filepath.Join(request.Workdir, ".git")); err != nil {
			result.Error = "delegate workdir is not a git checkout"
			return result
		}
	}
	return r.executeHost(ctx, request, agent)
}

// cancelledContext bridges the bus runtime cancellation bit into host calls.
func cancelledContext(invocationCancelled func() bool) (context.Context, context.CancelFunc) {
	return busclient.InvocationContext(context.Background(), 0, 50*time.Millisecond, invocationCancelled)
}
