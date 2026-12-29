package git

import (
	"encoding/json"
	"fmt"
	"sort"
	"strings"
	"sync"
	"time"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	EventPRWatch uint32 = 7431
	StagePRWatch uint32 = 7

	prWatchMaxEntries     = 64
	prWatchDefaultPollSec = 25
	prWatchMinPollSec     = 5
	prWatchMaxPollSec     = 120
	prWatchDefaultTimeout = 45 * 60
	prWatchMinTimeout     = 30
	prWatchMaxTimeout     = 4 * 60 * 60
	prWatchMaxWaitMS      = 25000
	prWatchMaxErrors      = 5
	prWatchMaxMergeRetry  = 5
	prWatchCINoneGraceSec = 25
)

// PRWatchState is the lifecycle state of an Aimee-managed PR watch.
type PRWatchState string

const (
	PRWatchWatching    PRWatchState = "watching"
	PRWatchMerged      PRWatchState = "merged"
	PRWatchReady       PRWatchState = "ready"
	PRWatchFailed      PRWatchState = "failed"
	PRWatchMergeFailed PRWatchState = "merge_failed"
	PRWatchTimeout     PRWatchState = "timeout"
	PRWatchCancelled   PRWatchState = "cancelled"
)

// PRWatchRecord is the wire representation of one watched PR.
type PRWatchRecord struct {
	ID                string       `json:"watch_id"`
	Owner             string       `json:"owner"`
	Repo              string       `json:"repo"`
	Number            int          `json:"number"`
	SessionID         string       `json:"session_id,omitempty"`
	Principal         string       `json:"principal,omitempty"`
	AutoMerge         bool         `json:"auto_merge"`
	MergeMethod       string       `json:"merge_method,omitempty"`
	ExpectedHeadSHA   string       `json:"expected_head_sha,omitempty"`
	PollIntervalSec   int          `json:"poll_interval_s"`
	TimeoutSec        int          `json:"timeout_s"`
	State             PRWatchState `json:"state"`
	CIVerdict         CIVerdict    `json:"ci_verdict,omitempty"`
	MergeSHA          string       `json:"merge_sha,omitempty"`
	Summary           string       `json:"summary,omitempty"`
	Error             string       `json:"error,omitempty"`
	Polls             int          `json:"polls"`
	ConsecutiveErrors int          `json:"consecutive_errors,omitempty"`
	MergeRetries      int          `json:"merge_retries,omitempty"`
	CreatedAtUnix     int64        `json:"created_at"`
	UpdatedAtUnix     int64        `json:"updated_at"`
	NextPollUnix      int64        `json:"next_poll_at,omitempty"`
	DeadlineUnix      int64        `json:"deadline_at"`
}

// IsTerminal reports whether the watch is finished and no further polls should run.
func (r PRWatchRecord) IsTerminal() bool {
	return r.State != PRWatchWatching
}

// PRWatchRequest is the JSON wire payload for StagePRWatch.
type PRWatchRequest struct {
	Op              string    `json:"op"`
	WatchID         string    `json:"watch_id,omitempty"`
	Owner           string    `json:"owner,omitempty"`
	Repo            string    `json:"repo,omitempty"`
	Number          int       `json:"number,omitempty"`
	SessionID       string    `json:"session_id,omitempty"`
	Principal       string    `json:"principal,omitempty"`
	AutoMerge       bool      `json:"auto_merge,omitempty"`
	MergeMethod     string    `json:"merge_method,omitempty"`
	ExpectedHeadSHA string    `json:"expected_head_sha,omitempty"`
	PollIntervalSec int       `json:"poll_interval_s,omitempty"`
	TimeoutSec      int       `json:"timeout_s,omitempty"`
	ActiveOnly      bool      `json:"active_only,omitempty"`
	WaitMS          int       `json:"wait_ms,omitempty"`
	CIVerdict       CIVerdict `json:"ci_verdict,omitempty"`
	PRClosed        bool      `json:"pr_closed,omitempty"`
	Merged          bool      `json:"merged,omitempty"`
	MergeSHA        string    `json:"merge_sha,omitempty"`
	MergeRetryable  bool      `json:"merge_retryable,omitempty"`
	MergeError      string    `json:"merge_error,omitempty"`
	FailureSummary  string    `json:"failure_summary,omitempty"`
	Error           string    `json:"error,omitempty"`
}

// PRWatchResponse is the JSON wire response for StagePRWatch.
type PRWatchResponse struct {
	OK          bool            `json:"ok"`
	Error       string          `json:"error,omitempty"`
	Action      string          `json:"action,omitempty"` // "poll_later", "merge", "done"
	WakeAgent   bool            `json:"wake_agent,omitempty"`
	TimedOut    bool            `json:"timed_out,omitempty"`
	Watch       *PRWatchRecord  `json:"watch,omitempty"`
	Watches     []PRWatchRecord `json:"watches,omitempty"`
	Expired     []PRWatchRecord `json:"expired,omitempty"`
	ActiveCount int             `json:"active_count"`
	NextDueSec  int64           `json:"next_due_s,omitempty"`
}

type prWatchEntry struct {
	rec  PRWatchRecord
	done chan struct{}
}

// PRWatchManager owns the bounded in-memory registry and state machine for
// Aimee-managed PR watches.
type PRWatchManager struct {
	mu      sync.Mutex
	seq     uint64
	entries map[string]*prWatchEntry
	nowFn   func() time.Time
}

// NewPRWatchManager creates a fresh PR watch registry.
func NewPRWatchManager() *PRWatchManager {
	return &PRWatchManager{
		entries: make(map[string]*prWatchEntry),
		nowFn:   time.Now,
	}
}

var defaultPRWatchManager = NewPRWatchManager()

func clampInt(v, def, minV, maxV int) int {
	if v <= 0 {
		return def
	}
	if v < minV {
		return minV
	}
	if v > maxV {
		return maxV
	}
	return v
}

func normalizeMergeMethod(method string) (string, bool) {
	switch strings.ToLower(strings.TrimSpace(method)) {
	case "", "squash":
		return "squash", true
	case "merge":
		return "merge", true
	case "rebase":
		return "rebase", true
	default:
		return "", false
	}
}

func validHexSHA(sha string) bool {
	if sha == "" {
		return true
	}
	if len(sha) > 64 {
		return false
	}
	for i := 0; i < len(sha); i++ {
		c := sha[i]
		if !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) {
			return false
		}
	}
	return true
}

func closeDone(e *prWatchEntry) {
	if e.done == nil {
		return
	}
	select {
	case <-e.done:
	default:
		close(e.done)
	}
}

func (m *PRWatchManager) activeCountLocked() int {
	n := 0
	for _, e := range m.entries {
		if !e.rec.IsTerminal() {
			n++
		}
	}
	return n
}

func (m *PRWatchManager) nextDueSecLocked(now int64) int64 {
	var minDelta int64
	found := false
	for _, e := range m.entries {
		if e.rec.IsTerminal() {
			continue
		}
		delta := e.rec.NextPollUnix - now
		if delta < 1 {
			delta = 1
		}
		if !found || delta < minDelta {
			minDelta = delta
			found = true
		}
	}
	return minDelta
}

func (m *PRWatchManager) evictIfFullLocked() {
	if len(m.entries) < prWatchMaxEntries {
		return
	}
	var victimID string
	var victimUpdated int64
	victimTerminal := false
	for id, e := range m.entries {
		term := e.rec.IsTerminal()
		if victimID == "" ||
			(term && !victimTerminal) ||
			(term == victimTerminal && e.rec.UpdatedAtUnix < victimUpdated) {
			victimID = id
			victimUpdated = e.rec.UpdatedAtUnix
			victimTerminal = term
		}
	}
	if victimID != "" {
		closeDone(m.entries[victimID])
		delete(m.entries, victimID)
	}
}

func (m *PRWatchManager) findLocked(watchID, owner, repo string, number int) *prWatchEntry {
	if watchID != "" {
		return m.entries[watchID]
	}
	if owner == "" || repo == "" || number <= 0 {
		return nil
	}
	var best *prWatchEntry
	for _, e := range m.entries {
		if strings.EqualFold(e.rec.Owner, owner) && strings.EqualFold(e.rec.Repo, repo) && e.rec.Number == number {
			if best == nil || (!e.rec.IsTerminal() && best.rec.IsTerminal()) || e.rec.UpdatedAtUnix > best.rec.UpdatedAtUnix {
				best = e
			}
		}
	}
	return best
}

// Register idempotently registers or refreshes a PR watch.
func (m *PRWatchManager) Register(req PRWatchRequest) PRWatchResponse {
	owner := strings.TrimSpace(req.Owner)
	repo := strings.TrimSpace(req.Repo)
	if owner == "" || repo == "" || req.Number <= 0 {
		return PRWatchResponse{OK: false, Error: "owner, repo, and positive number are required"}
	}
	method, ok := normalizeMergeMethod(req.MergeMethod)
	if !ok {
		return PRWatchResponse{OK: false, Error: "merge_method must be squash, merge, or rebase"}
	}
	if !validHexSHA(req.ExpectedHeadSHA) {
		return PRWatchResponse{OK: false, Error: "expected_head_sha must be hex"}
	}

	pollSec := clampInt(req.PollIntervalSec, prWatchDefaultPollSec, prWatchMinPollSec, prWatchMaxPollSec)
	timeoutSec := clampInt(req.TimeoutSec, prWatchDefaultTimeout, prWatchMinTimeout, prWatchMaxTimeout)

	m.mu.Lock()
	defer m.mu.Unlock()
	now := m.nowFn().Unix()

	// Refresh existing active watch for the same PR rather than duplicating it.
	if existing := m.findLocked("", owner, repo, req.Number); existing != nil && !existing.rec.IsTerminal() {
		existing.rec.AutoMerge = req.AutoMerge
		existing.rec.MergeMethod = method
		if req.ExpectedHeadSHA != "" {
			existing.rec.ExpectedHeadSHA = req.ExpectedHeadSHA
		}
		if req.SessionID != "" {
			existing.rec.SessionID = req.SessionID
		}
		if req.Principal != "" {
			existing.rec.Principal = req.Principal
		}
		existing.rec.PollIntervalSec = pollSec
		existing.rec.TimeoutSec = timeoutSec
		existing.rec.DeadlineUnix = now + int64(timeoutSec)
		existing.rec.NextPollUnix = now
		existing.rec.UpdatedAtUnix = now
		rec := existing.rec
		return PRWatchResponse{
			OK:          true,
			Watch:       &rec,
			ActiveCount: m.activeCountLocked(),
			NextDueSec:  m.nextDueSecLocked(now),
		}
	}

	m.evictIfFullLocked()
	m.seq++
	id := fmt.Sprintf("prw_%d", m.seq)
	entry := &prWatchEntry{
		rec: PRWatchRecord{
			ID:              id,
			Owner:           owner,
			Repo:            repo,
			Number:          req.Number,
			SessionID:       req.SessionID,
			Principal:       req.Principal,
			AutoMerge:       req.AutoMerge,
			MergeMethod:     method,
			ExpectedHeadSHA: req.ExpectedHeadSHA,
			PollIntervalSec: pollSec,
			TimeoutSec:      timeoutSec,
			State:           PRWatchWatching,
			CIVerdict:       CIPending,
			CreatedAtUnix:   now,
			UpdatedAtUnix:   now,
			NextPollUnix:    now,
			DeadlineUnix:    now + int64(timeoutSec),
		},
		done: make(chan struct{}),
	}
	m.entries[id] = entry
	rec := entry.rec
	return PRWatchResponse{
		OK:          true,
		Watch:       &rec,
		ActiveCount: m.activeCountLocked(),
		NextDueSec:  m.nextDueSecLocked(now),
	}
}

// Status returns one watch by watch_id or (owner, repo, number).
func (m *PRWatchManager) Status(req PRWatchRequest) PRWatchResponse {
	m.mu.Lock()
	defer m.mu.Unlock()
	now := m.nowFn().Unix()
	e := m.findLocked(req.WatchID, req.Owner, req.Repo, req.Number)
	if e == nil {
		return PRWatchResponse{OK: false, Error: "PR watch not found", ActiveCount: m.activeCountLocked()}
	}
	rec := e.rec
	return PRWatchResponse{
		OK:          true,
		Watch:       &rec,
		ActiveCount: m.activeCountLocked(),
		NextDueSec:  m.nextDueSecLocked(now),
	}
}

// List returns watches sorted newest-first, optionally filtered by active state or session_id.
func (m *PRWatchManager) List(req PRWatchRequest) PRWatchResponse {
	m.mu.Lock()
	defer m.mu.Unlock()
	now := m.nowFn().Unix()
	out := make([]PRWatchRecord, 0, len(m.entries))
	for _, e := range m.entries {
		if req.ActiveOnly && e.rec.IsTerminal() {
			continue
		}
		if req.SessionID != "" && e.rec.SessionID != req.SessionID {
			continue
		}
		out = append(out, e.rec)
	}
	sort.Slice(out, func(i, j int) bool {
		if out[i].UpdatedAtUnix != out[j].UpdatedAtUnix {
			return out[i].UpdatedAtUnix > out[j].UpdatedAtUnix
		}
		return out[i].ID > out[j].ID
	})
	return PRWatchResponse{
		OK:          true,
		Watches:     out,
		ActiveCount: m.activeCountLocked(),
		NextDueSec:  m.nextDueSecLocked(now),
	}
}

// Cancel stops an active watch.
func (m *PRWatchManager) Cancel(req PRWatchRequest) PRWatchResponse {
	m.mu.Lock()
	defer m.mu.Unlock()
	now := m.nowFn().Unix()
	e := m.findLocked(req.WatchID, req.Owner, req.Repo, req.Number)
	if e == nil {
		return PRWatchResponse{OK: false, Error: "PR watch not found", ActiveCount: m.activeCountLocked()}
	}
	if !e.rec.IsTerminal() {
		e.rec.State = PRWatchCancelled
		e.rec.Summary = "watch cancelled"
		e.rec.UpdatedAtUnix = now
		e.rec.NextPollUnix = 0
		closeDone(e)
	}
	rec := e.rec
	return PRWatchResponse{
		OK:          true,
		Watch:       &rec,
		ActiveCount: m.activeCountLocked(),
		NextDueSec:  m.nextDueSecLocked(now),
	}
}

// Due expires overdue watches and returns active watches ready to poll now.
// To prevent duplicate polls while a server poll is in flight, each returned
// due watch advances NextPollUnix by PollIntervalSec immediately.
func (m *PRWatchManager) Due() PRWatchResponse {
	m.mu.Lock()
	defer m.mu.Unlock()
	now := m.nowFn().Unix()
	var due []PRWatchRecord
	var expired []PRWatchRecord
	for _, e := range m.entries {
		if e.rec.IsTerminal() {
			continue
		}
		if now >= e.rec.DeadlineUnix {
			e.rec.State = PRWatchTimeout
			e.rec.Summary = fmt.Sprintf("PR #%d watch timed out after %ds while CI remained %s",
				e.rec.Number, e.rec.TimeoutSec, e.rec.CIVerdict)
			e.rec.UpdatedAtUnix = now
			e.rec.NextPollUnix = 0
			closeDone(e)
			expired = append(expired, e.rec)
			continue
		}
		if now >= e.rec.NextPollUnix {
			e.rec.NextPollUnix = now + int64(e.rec.PollIntervalSec)
			e.rec.UpdatedAtUnix = now
			due = append(due, e.rec)
		}
	}
	return PRWatchResponse{
		OK:          true,
		Watches:     due,
		Expired:     expired,
		ActiveCount: m.activeCountLocked(),
		NextDueSec:  m.nextDueSecLocked(now),
	}
}

// Report folds one CI poll or merge attempt into the watch state machine.
func (m *PRWatchManager) Report(req PRWatchRequest) PRWatchResponse {
	m.mu.Lock()
	defer m.mu.Unlock()
	now := m.nowFn().Unix()
	e := m.findLocked(req.WatchID, req.Owner, req.Repo, req.Number)
	if e == nil {
		return PRWatchResponse{OK: false, Error: "PR watch not found", ActiveCount: m.activeCountLocked()}
	}
	if e.rec.IsTerminal() {
		rec := e.rec
		return PRWatchResponse{
			OK:          true,
			Action:      "done",
			Watch:       &rec,
			ActiveCount: m.activeCountLocked(),
			NextDueSec:  m.nextDueSecLocked(now),
		}
	}

	e.rec.UpdatedAtUnix = now

	// 1. Explicit merge or external close takes precedence.
	if req.Merged {
		e.rec.State = PRWatchMerged
		e.rec.CIVerdict = CISuccess
		e.rec.MergeSHA = req.MergeSHA
		e.rec.Error = ""
		e.rec.NextPollUnix = 0
		if req.MergeSHA != "" {
			e.rec.Summary = fmt.Sprintf("PR #%d (%s/%s) passed CI and merged (%s)", e.rec.Number, e.rec.Owner, e.rec.Repo, req.MergeSHA)
		} else {
			e.rec.Summary = fmt.Sprintf("PR #%d (%s/%s) passed CI and merged", e.rec.Number, e.rec.Owner, e.rec.Repo)
		}
		closeDone(e)
		rec := e.rec
		return PRWatchResponse{
			OK:          true,
			Action:      "done",
			WakeAgent:   true,
			Watch:       &rec,
			ActiveCount: m.activeCountLocked(),
			NextDueSec:  m.nextDueSecLocked(now),
		}
	}

	if req.PRClosed {
		e.rec.State = PRWatchCancelled
		e.rec.Summary = fmt.Sprintf("PR #%d (%s/%s) was closed without merging", e.rec.Number, e.rec.Owner, e.rec.Repo)
		e.rec.NextPollUnix = 0
		closeDone(e)
		rec := e.rec
		return PRWatchResponse{
			OK:          true,
			Action:      "done",
			WakeAgent:   true,
			Watch:       &rec,
			ActiveCount: m.activeCountLocked(),
			NextDueSec:  m.nextDueSecLocked(now),
		}
	}

	if req.MergeRetryable {
		e.rec.MergeRetries++
		if e.rec.MergeRetries < prWatchMaxMergeRetry {
			e.rec.NextPollUnix = now + int64(e.rec.PollIntervalSec)
			e.rec.Error = req.MergeError
			rec := e.rec
			return PRWatchResponse{
				OK:          true,
				Action:      "poll_later",
				Watch:       &rec,
				ActiveCount: m.activeCountLocked(),
				NextDueSec:  m.nextDueSecLocked(now),
			}
		}
	}

	if req.MergeError != "" {
		e.rec.State = PRWatchMergeFailed
		e.rec.Error = req.MergeError
		e.rec.Summary = fmt.Sprintf("PR #%d (%s/%s) merge failed: %s", e.rec.Number, e.rec.Owner, e.rec.Repo, req.MergeError)
		e.rec.NextPollUnix = 0
		closeDone(e)
		rec := e.rec
		return PRWatchResponse{
			OK:          true,
			Action:      "done",
			WakeAgent:   true,
			Watch:       &rec,
			ActiveCount: m.activeCountLocked(),
			NextDueSec:  m.nextDueSecLocked(now),
		}
	}

	// 2. CI poll verdict.
	e.rec.Polls++
	if req.CIVerdict != "" {
		e.rec.CIVerdict = req.CIVerdict
	}

	switch req.CIVerdict {
	case CIFailure:
		e.rec.State = PRWatchFailed
		e.rec.ConsecutiveErrors = 0
		e.rec.NextPollUnix = 0
		if req.FailureSummary != "" {
			e.rec.Summary = req.FailureSummary
		} else {
			e.rec.Summary = fmt.Sprintf("PR #%d (%s/%s) CI failed", e.rec.Number, e.rec.Owner, e.rec.Repo)
		}
		closeDone(e)
		rec := e.rec
		return PRWatchResponse{
			OK:          true,
			Action:      "done",
			WakeAgent:   true,
			Watch:       &rec,
			ActiveCount: m.activeCountLocked(),
			NextDueSec:  m.nextDueSecLocked(now),
		}

	case CISuccess, CINone:
		e.rec.ConsecutiveErrors = 0
		// Right after a push, GitHub Actions can take ~10-20s to create check runs.
		// Require one grace poll before trusting CINone ("zero checks reported")
		// so a freshly pushed PR is never merged before CI starts. Real CISuccess
		// (actual passing checks) still acts immediately.
		if req.CIVerdict == CINone && e.rec.Polls == 1 && (now-e.rec.CreatedAtUnix) < prWatchCINoneGraceSec {
			grace := int64(e.rec.PollIntervalSec)
			if grace > 15 {
				grace = 15
			}
			e.rec.CIVerdict = CIPending
			e.rec.NextPollUnix = now + grace
			rec := e.rec
			return PRWatchResponse{
				OK:          true,
				Action:      "poll_later",
				Watch:       &rec,
				ActiveCount: m.activeCountLocked(),
				NextDueSec:  m.nextDueSecLocked(now),
			}
		}
		if e.rec.AutoMerge {
			rec := e.rec
			return PRWatchResponse{
				OK:          true,
				Action:      "merge",
				Watch:       &rec,
				ActiveCount: m.activeCountLocked(),
				NextDueSec:  m.nextDueSecLocked(now),
			}
		}
		e.rec.State = PRWatchReady
		e.rec.NextPollUnix = 0
		e.rec.Summary = fmt.Sprintf("PR #%d (%s/%s) passed all CI checks and is ready to merge", e.rec.Number, e.rec.Owner, e.rec.Repo)
		closeDone(e)
		rec := e.rec
		return PRWatchResponse{
			OK:          true,
			Action:      "done",
			WakeAgent:   true,
			Watch:       &rec,
			ActiveCount: m.activeCountLocked(),
			NextDueSec:  m.nextDueSecLocked(now),
		}

	case CIPending:
		e.rec.ConsecutiveErrors = 0
		e.rec.NextPollUnix = now + int64(e.rec.PollIntervalSec)
		rec := e.rec
		return PRWatchResponse{
			OK:          true,
			Action:      "poll_later",
			Watch:       &rec,
			ActiveCount: m.activeCountLocked(),
			NextDueSec:  m.nextDueSecLocked(now),
		}

	default: // CIError or unknown
		e.rec.ConsecutiveErrors++
		e.rec.Error = req.Error
		if e.rec.ConsecutiveErrors >= prWatchMaxErrors {
			e.rec.State = PRWatchFailed
			e.rec.NextPollUnix = 0
			e.rec.Summary = fmt.Sprintf("PR #%d (%s/%s) CI polling failed %d times: %s",
				e.rec.Number, e.rec.Owner, e.rec.Repo, e.rec.ConsecutiveErrors, req.Error)
			closeDone(e)
			rec := e.rec
			return PRWatchResponse{
				OK:          true,
				Action:      "done",
				WakeAgent:   true,
				Watch:       &rec,
				ActiveCount: m.activeCountLocked(),
				NextDueSec:  m.nextDueSecLocked(now),
			}
		}
		e.rec.NextPollUnix = now + int64(e.rec.PollIntervalSec)
		rec := e.rec
		return PRWatchResponse{
			OK:          true,
			Action:      "poll_later",
			Watch:       &rec,
			ActiveCount: m.activeCountLocked(),
			NextDueSec:  m.nextDueSecLocked(now),
		}
	}
}

// Wait blocks until the watched PR leaves "watching" state or waitMS elapses.
func (m *PRWatchManager) Wait(req PRWatchRequest, cancelled func() bool) PRWatchResponse {
	waitMS := clampInt(req.WaitMS, 20000, 50, prWatchMaxWaitMS)

	m.mu.Lock()
	e := m.findLocked(req.WatchID, req.Owner, req.Repo, req.Number)
	if e == nil {
		ac := m.activeCountLocked()
		m.mu.Unlock()
		return PRWatchResponse{OK: false, Error: "PR watch not found", ActiveCount: ac}
	}
	if e.rec.IsTerminal() {
		rec := e.rec
		ac := m.activeCountLocked()
		m.mu.Unlock()
		return PRWatchResponse{OK: true, Watch: &rec, ActiveCount: ac}
	}
	done := e.done
	id := e.rec.ID
	m.mu.Unlock()

	timer := time.NewTimer(time.Duration(waitMS) * time.Millisecond)
	defer timer.Stop()
	ticker := time.NewTicker(100 * time.Millisecond)
	defer ticker.Stop()

	timedOut := false
	for {
		select {
		case <-done:
			goto finished
		case <-timer.C:
			timedOut = true
			goto finished
		case <-ticker.C:
			if cancelled != nil && cancelled() {
				timedOut = true
				goto finished
			}
		}
	}

finished:
	m.mu.Lock()
	defer m.mu.Unlock()
	now := m.nowFn().Unix()
	cur := m.entries[id]
	if cur == nil {
		return PRWatchResponse{OK: false, Error: "PR watch evicted", ActiveCount: m.activeCountLocked()}
	}
	rec := cur.rec
	return PRWatchResponse{
		OK:          true,
		TimedOut:    timedOut && !rec.IsTerminal(),
		Watch:       &rec,
		ActiveCount: m.activeCountLocked(),
		NextDueSec:  m.nextDueSecLocked(now),
	}
}

func handlePRWatch(mgr *PRWatchManager, invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	var req PRWatchRequest
	if err := json.Unmarshal(request, &req); err != nil {
		return nil, ring.ModuleStatusInvalidRequest
	}
	var resp PRWatchResponse
	switch req.Op {
	case "register":
		resp = mgr.Register(req)
	case "status":
		resp = mgr.Status(req)
	case "list":
		resp = mgr.List(req)
	case "cancel":
		resp = mgr.Cancel(req)
	case "due":
		resp = mgr.Due()
	case "report":
		resp = mgr.Report(req)
	case "wait":
		resp = mgr.Wait(req, invocation.Cancelled)
		if invocation.Cancelled() {
			return nil, ring.ModuleStatusCancelled
		}
	default:
		return nil, ring.ModuleStatusInvalidRequest
	}
	encoded, err := json.Marshal(resp)
	if err != nil || uint32(len(encoded)) > ring.ModuleMessageMaxBody {
		return nil, ring.ModuleStatusInternal
	}
	return encoded, ring.ModuleStatusOK
}
