// Package workflowstore maps workflow engine operations to the aimee domain
// contract. It is not a database driver and owns no connection or schema.
//
// It used to be the engine's SQLite driver: it opened $home/aimee.db -- the
// DB1 module's own file -- ran its own CREATE TABLE and ALTER ladder against it,
// and issued its own queries and recursive CTEs. Two processes with two schema
// authorities on one file, which is the arrangement the module doctrine exists
// to prevent and which scripts/validation/db1-module-wfe-coexistence.sh
// measured rather than argued about.
//
// Every one of those statements is now an operation the module serves, and this
// package is the mapping between the engine's vocabulary and that contract. The
// method set is unchanged, deliberately: the engine and its API surface were not
// the thing being fixed, and a port that also redesigned its callers would have
// been impossible to review against the behaviour it replaced.
//
// Two properties are worth stating because they are what make the mapping safe:
//
//   - No transaction spans two calls. Each of the engine's transactions became
//     ONE module operation, because a transaction assembled from separate calls
//     across a wire is not a transaction. Where a method below looks like it is
//     composing (WorkItemByProposal is a lookup then a fetch), the composition
//     is a read that was already two statements and needed no atomicity.
//   - Not-found stays sql.ErrNoRows. Callers in internal/api test for it, and a
//     port that quietly changed which error means "no such run" would change
//     which HTTP status a caller sees.
package workflowstore

import (
	"context"
	"database/sql"
	"errors"
	"fmt"

	wire "github.com/RakuenSoftware/aimee/server-go/aimee"
)

// listCeiling bounds every list the engine asks for. The module refuses more
// than its own max_rows anyway; naming it here means a caller that wants "all
// of them" gets a number rather than a silently truncated page.
const listCeiling = 512

// ListCeiling is the most work items WorkItems returns; a listing that long may
// be truncated.
const ListCeiling = listCeiling

// WorkItemChangedKind is the store's announcement that a lifecycle write
// committed (aimee-work-item-changed, ouroboros ring D14): 4096 + 30*256 + 24.
// The workflow engine dispatches on it instead of sweeping on a timer.
const WorkItemChangedKind uint32 = 11800

// Store is the engine's handle on the aimee domain module.
type Store struct {
	client *wire.Client
}

// EvalCandidate is the workflow selector's read-only view of an admitted
// regression. State transitions remain owned by the telemetry family.
type EvalCandidate = wire.EvalCandidate

// OpenBus seats the store on a module-bus client. There is no Open(path): the
// engine no longer has a path, which is the point of the change.
func OpenBus(client *wire.Client) (*Store, error) {
	if client == nil {
		return nil, errors.New("workflow store needs a module bus client")
	}
	return &Store{client: client}, nil
}

// Close releases nothing: the bus client's lifetime belongs to whoever attached
// it. Kept so callers that defer Close on a store keep compiling and keep
// meaning the same thing.
func (s *Store) Close() error { return nil }

func (s *Store) ready() error {
	if s == nil || s.client == nil {
		return errors.New("workflow store is not configured")
	}
	return nil
}

func (s *Store) EvalCandidates(ctx context.Context, state string, max int) ([]EvalCandidate, error) {
	if err := s.ready(); err != nil {
		return nil, err
	}
	return s.client.EvalCandidateList(ctx, state, max)
}

// notFound turns the module's "no row" into the error the API layer already
// tests for.
func notFound(what string) error {
	return fmt.Errorf("%s: %w", what, sql.ErrNoRows)
}

type DelegateJobMapping struct {
	ExecutionKey string
	JobID        int
}

const terminalCancellationBatchSize = 8

type CreateWorkItem struct {
	ID              string
	Repo            string
	ProposalPath    string
	WorkflowName    string
	WorkflowVersion string
	StartStage      string
	Mode            string
	Submitter       string
	ParentID        string
	SourcePath      string
	MaxCostUSD      float64
}

var ErrAdmissionFull = errors.New("trigger admission full")

type WorkItem struct {
	ID                string  `json:"id"`
	Repo              string  `json:"repo"`
	ProposalPath      string  `json:"-"`
	WorkflowName      string  `json:"workflow"`
	WorkflowVersion   string  `json:"version"`
	Stage             string  `json:"stage"`
	State             string  `json:"state"`
	Mode              string  `json:"mode"`
	PauseReason       string  `json:"pause_reason"`
	ContentHash       string  `json:"content_hash,omitempty"`
	PRRef             string  `json:"pr_ref"`
	Submitter         string  `json:"submitter"`
	CumulativeCostUSD float64 `json:"cum_cost_usd"`
	ReservedCostUSD   float64 `json:"reserved_cost_usd"`
	ReservationState  string  `json:"-"`
	MaxCostUSD        float64 `json:"work_item_max_cost_usd"`
	OverrideCount     int     `json:"override_count"`
	ParentID          string  `json:"parent_id,omitempty"`
	Worktree          string  `json:"worktree,omitempty"`
	SourcePath        string  `json:"-"`
	UpdatedAt         string  `json:"updated_at"`
}

type Event struct {
	ID          int64   `json:"id"`
	WorkItemID  string  `json:"work_item_id,omitempty"`
	Stage       string  `json:"stage"`
	Kind        string  `json:"kind"`
	Actor       string  `json:"actor"`
	Detail      string  `json:"detail"`
	ContentHash string  `json:"content_hash,omitempty"`
	CostUSD     float64 `json:"cost_usd"`
	CreatedAt   string  `json:"created_at"`
}

type BudgetReservation struct {
	RootID     string
	Amount     float64
	MaxUSD     float64
	Allowed    bool
	Busy       bool
	ReplayOnly bool
}

type ReviewOutcome struct {
	Attempts         int
	IdenticalRepeats int
	Parked           bool
	PauseReason      string
}

// workItemFromRow is written once against the generated row type. The engine's
// WorkItem and the module's reply carry the same values under different names,
// and doing this conversion in each caller is how two of them come to disagree.
func workItemFromRow(row wire.WorkItemGet) WorkItem {
	return WorkItem{
		ID:                row.WorkItemID,
		Repo:              row.Repo,
		ProposalPath:      row.ProposalPath,
		WorkflowName:      row.WorkflowName,
		WorkflowVersion:   row.WorkflowVersion,
		Stage:             row.CurrentStage,
		State:             row.State,
		Mode:              row.Mode,
		PauseReason:       row.PauseReason,
		ContentHash:       row.ContentHash,
		PRRef:             row.PRRef,
		Submitter:         row.Submitter,
		CumulativeCostUSD: row.CumCostUSD,
		ReservedCostUSD:   row.ReservedCostUSD,
		ReservationState:  row.ReservationState,
		MaxCostUSD:        row.WorkItemMaxCostUSD,
		OverrideCount:     row.OverrideCount,
		ParentID:          row.ParentID,
		Worktree:          row.Worktree,
		SourcePath:        row.SourcePath,
		UpdatedAt:         row.UpdatedAt,
	}
}

func workItemFromListRow(row wire.WorkItemList) WorkItem {
	return workItemFromRow(wire.WorkItemGet(row))
}

// ---------------------------------------------------------------------------
// Work items

func (s *Store) CreateWorkItem(ctx context.Context, in CreateWorkItem) error {
	return s.createWorkItem(ctx, in, 0)
}

// AdmitRoot creates a run only while fewer than cap root runs are active. The
// count and the insert are one operation in the module: counting here and
// inserting there is the check-then-act race the cap exists to prevent.
func (s *Store) AdmitRoot(ctx context.Context, in CreateWorkItem, cap int) error {
	return s.createWorkItem(ctx, in, cap)
}

func (s *Store) createWorkItem(ctx context.Context, in CreateWorkItem, cap int) error {
	if err := s.ready(); err != nil {
		return err
	}
	if in.ID == "" || in.ProposalPath == "" || in.WorkflowName == "" || in.StartStage == "" {
		return errors.New("work item id, proposal path, workflow, and start stage are required")
	}
	outcome, err := s.client.WfeCreateWorkItem(ctx, in.ID, in.Repo, in.ProposalPath, in.WorkflowName,
		in.WorkflowVersion, in.StartStage, in.Mode, in.Submitter, in.ParentID, in.SourcePath,
		in.MaxCostUSD, cap)
	if err != nil {
		return fmt.Errorf("create work item: %w", err)
	}
	switch outcome {
	case 1:
		return fmt.Errorf("%w (cap %d active root workflows)", ErrAdmissionFull, cap)
	case 2:
		// A stop won the race. Callers match on this text, and it is the
		// accurate description: the insert was refused because the parent had
		// already left the state that would have made the child legitimate.
		return errors.New("parent work item is not active")
	}
	return nil
}

func (s *Store) WorkItem(ctx context.Context, id string) (WorkItem, error) {
	if err := s.ready(); err != nil {
		return WorkItem{}, err
	}
	row, err := s.client.WorkItemGet(ctx, id)
	if err != nil {
		return WorkItem{}, err
	}
	if row.WorkItemID == "" {
		return WorkItem{}, notFound("work item " + id)
	}
	return workItemFromRow(row), nil
}

func (s *Store) WorkItemByProposal(ctx context.Context, repo, proposalPath string) (WorkItem, error) {
	if err := s.ready(); err != nil {
		return WorkItem{}, err
	}
	id, err := s.client.WorkItemIDByProposal(ctx, repo, proposalPath)
	if err != nil {
		return WorkItem{}, err
	}
	if id == "" {
		return WorkItem{}, notFound("work item for proposal " + proposalPath)
	}
	return s.WorkItem(ctx, id)
}

// GitProposalIdentity is the proposal path a git-sourced run is filed under.
// The blob hash alone is not enough: the same content built by a different
// workflow, or in a different mode, is a different run.
func GitProposalIdentity(proposalHash, workflow, mode string) string {
	return fmt.Sprintf("git:%s:%s:%s", proposalHash, workflow, mode)
}

// WorkItemByGitProposal finds both the current blob-based trigger identity and
// the older commit-qualified identity. A proposal that has not changed must not
// be filed again merely because its watched branch advanced -- which is why the
// legacy form is matched by SUFFIX: the old identity carried a commit in front
// of the part that actually identifies the work.
func (s *Store) WorkItemByGitProposal(ctx context.Context, repo, proposalHash, workflow,
	mode string) (WorkItem, error) {
	if err := s.ready(); err != nil {
		return WorkItem{}, err
	}
	identity := GitProposalIdentity(proposalHash, workflow, mode)
	legacySuffix := fmt.Sprintf(":%s:%s:%s", proposalHash, workflow, mode)
	id, err := s.client.WfeWorkItemIDByGitProposal(ctx, repo, identity, legacySuffix)
	if err != nil {
		return WorkItem{}, err
	}
	if id == "" {
		return WorkItem{}, notFound("work item for git proposal " + identity)
	}
	return s.WorkItem(ctx, id)
}

func (s *Store) WorkItems(ctx context.Context) ([]WorkItem, error) {
	if err := s.ready(); err != nil {
		return nil, err
	}
	rows, err := s.client.WorkItemList(ctx, listCeiling)
	if err != nil {
		return nil, err
	}
	items := make([]WorkItem, 0, len(rows))
	for _, row := range rows {
		items = append(items, workItemFromListRow(row))
	}
	return items, nil
}

func (s *Store) SetWorktree(ctx context.Context, workItemID, worktree string) error {
	if err := s.ready(); err != nil {
		return err
	}
	return s.client.WorkItemSetWorktree(ctx, workItemID, worktree)
}

func (s *Store) SetPRRef(ctx context.Context, workItemID, prRef string) error {
	if err := s.ready(); err != nil {
		return err
	}
	return s.client.WorkItemSetPRRef(ctx, workItemID, prRef)
}

func (s *Store) Children(ctx context.Context, parentID string) ([]WorkItem, error) {
	if err := s.ready(); err != nil {
		return nil, err
	}
	ids, err := s.client.WfeChildrenList(ctx, parentID, listCeiling)
	if err != nil {
		return nil, err
	}
	children := make([]WorkItem, 0, len(ids))
	for _, id := range ids {
		child, err := s.WorkItem(ctx, id)
		if err != nil {
			// A child that vanished between the list and the fetch is not an
			// error: the caller asked what the children are, and that one is no
			// longer among them.
			if errors.Is(err, sql.ErrNoRows) {
				continue
			}
			return nil, err
		}
		children = append(children, child)
	}
	return children, nil
}

func (s *Store) ActiveRootCount(ctx context.Context) (int, error) {
	if err := s.ready(); err != nil {
		return 0, err
	}
	return s.client.WfeActiveRootCount(ctx)
}

func (s *Store) DescendantIDs(ctx context.Context, workItemID string) ([]string, error) {
	if err := s.ready(); err != nil {
		return nil, err
	}
	return s.client.WfeDescendantIDs(ctx, workItemID, listCeiling)
}

func (s *Store) Delete(ctx context.Context, workItemID string) error {
	if err := s.ready(); err != nil {
		return err
	}
	return s.client.WfeDeleteTree(ctx, workItemID)
}
